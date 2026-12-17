/*
 * SPDX-FileCopyrightText: 2015-2025 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdbool.h>
#include <stddef.h>
#include <sys/param.h>
#include "esp_log.h"
#include "esp_heap_caps.h"
#include "driver/gpio.h"
#include "sd_protocol_defs.h"
#include "driver/sdspi_host.h"
#include "sdspi_private.h"
#include "sdspi_crc.h"
#include "alignment.h"
#include "sample_lba.h"
#include "stream.h"
#include "boundary_plan.h"
#include "retry_policy.h"
#include "token_timer.h"
#include "window.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "soc/soc_memory_layout.h"
#include "esp_private/esp_cache_private.h"

/// Max number of transactions in flight (used in start_command_write_blocks)
#define SDSPI_TRANSACTION_COUNT 4
#define SDSPI_MOSI_IDLE_VAL     0xff    //!< Data value which causes MOSI to stay high
#define GPIO_UNUSED 0xff                //!< Flag indicating that CD/WP is unused
/// Size of the buffer returned by get_block_buf
#define SDSPI_BLOCK_BUF_SIZE    (SDSPI_MAX_DATA_LEN + 4)
/// Maximum number of dummy bytes between the request and response (minimum is 1)
#define SDSPI_RESPONSE_MAX_DELAY  8

/**
 * @brief Structure containing run time configuration for a single SD slot
 *
 * The slot info is referenced to by an sdspi_dev_handle_t (alias int). The handle may be the raw
 * pointer to the slot info itself (force converted to, new API in IDFv4.2), or the index of the
 * s_slot array (deprecated API). Returning the raw pointer to the caller instead of storing it
 * locally can save some static memory.
 */
typedef struct {
    spi_host_device_t   host_id; //!< SPI host id.
    spi_device_handle_t spi_handle; //!< SPI device handle, used for transactions
    uint8_t* block_buf;
    /// semaphore of gpio interrupt
    SemaphoreHandle_t   semphr_int;
    uint16_t duty_cycle_pos;  ///< Duty cycle of positive clock, in 1/256th increments (128 = 50%/50% duty). Setting this to 0 (=not setting it) is equivalent to setting this to 128.
    uint8_t gpio_cs;            //!< CS GPIO, or GPIO_UNUSED
    uint8_t gpio_cd;            //!< Card detect GPIO, or GPIO_UNUSED
    uint8_t gpio_wp;            //!< Write protect GPIO, or GPIO_UNUSED
    uint8_t gpio_int;           //!< Write protect GPIO, or GPIO_UNUSED
    uint8_t poll_busy_start_command_timeout;  ///< Timeout value in milliseconds the driver will be waiting for MISO to be high before sending commands.
    /// GPIO write protect polarity.
    /// 0 means "active low", i.e. card is protected when the GPIO is low;
    /// 1 means "active high", i.e. card is protected when GPIO is high.
    uint8_t gpio_wp_polarity : 1;
    /// Set to 1 if the higher layer has asked the card to enable CRC checks
    uint8_t data_crc_enabled : 1;
    bool ph106f_base_valid;
    bool ph106f_armed;
    /* 0=off, 1=verified shifted CSD, 2=paired CMD55, then consume. */
    uint8_t ph107_phase;
    bool ph107c_scr_valid, ph107c_clock_valid;
    uint8_t ph107c_scr[8];
    unsigned ph107d_seq;
    bool ph107e1_closed;
    bool ph108_fs_ready,ph108_fs_fault;
    TaskHandle_t ph108_write_owner;
    uint32_t ph108_write_limit,ph108_writes_left,ph108_capacity;
    bool ph107e2_post_pending;
    unsigned ph107e4_round;
    uint8_t (*ph107d_ref)[512];
    unsigned ph107d_ref_count[PH107D3_COUNT];
    bool ph107d_scr_ok;
    unsigned ph107d_recover_count[PH107D3_COUNT];
    uint8_t ph106f_base_csd[16];
    /// Intermediate buffer used when application buffer is not in DMA memory;
    /// allocated on demand, SDSPI_BLOCK_BUF_SIZE bytes long. May be zero.
} slot_info_t;

// Reserved for old API to be back-compatible
static slot_info_t *s_slots[SOC_SPI_PERIPH_NUM] = {};
static const char *TAG = "sdspi_host";

static const bool use_polling = true;
static const bool no_use_polling = true;

typedef struct {
    uint8_t bytes[4096];
    unsigned seq, used;
    bool overflow;
    int tail_ret;
    bool recovered;
    ph107_result decoded;
} ph107d_capture_t;

typedef struct {
    ph107d_capture_t *sector;
    unsigned sector_lba;
    bool sector_allowed;
    uint8_t initial[16], poll[8], tail[4], csd[16], crc[2];
    bool tail_valid, csd_valid, recovered;
    int opcode, tail_result;
    bool initial_valid;
    unsigned polls;
    int stage, bad, busy;
    unsigned extra, expected;
    uint8_t ssr_polls[256], ssr_tail[80], ssr_data[64], ssr_crc[2];
    unsigned ssr_poll_len, initial_len;
    bool ssr_tail_valid, ssr_data_valid;
    int ssr_tail_ret;
    bool ph107_ssr_allowed, ph107_ssr_recovered;
    bool ph107c_scr_allowed, ph107c_scr_recovered;
    int ph107_rc;
    ph107_result ph107_info;
} ph106d_trace_t;

/* PH106F: strict, card-local, one-command recovery of the observed framing.
 * CRC16 here is the protocol big-endian value, with init 0. */
static uint16_t ph106f_crc16(const uint8_t *data, size_t n)
{
    uint16_t c = 0;
    while (n--) {
        c ^= (uint16_t)*data++ << 8;
        for (unsigned j = 0; j < 8; ++j)
            c = (uint16_t)((c << 1) ^ ((c & 0x8000) ? 0x1021 : 0));
    }
    return c;
}
static bool ph106f_valid_csd(const uint8_t *p, const uint8_t *crc)
{
    return (p[0] >> 6) == 1 && (p[15] & 1) &&
           sdspi_crc7(p, 15) == (p[15] >> 1) &&
           ph106f_crc16(p, 16) == (((uint16_t)crc[0] << 8) | crc[1]);
}
/* Only the two experimentally verified command contexts are allowed.
 * The common parser is independent of the card's exact payload bytes. */
static bool ph107_recover(slot_info_t *slot, ph106d_trace_t *t, uint8_t *data, size_t len)
{
    if (!t || !slot->data_crc_enabled || t->stage!=4 || !t->initial_valid || t->initial_len!=16)
        return false;
    uint8_t raw[352], decoded[64];
    unsigned rb;
    size_t n;
    memcpy(raw,t->initial,16);
    if (len==16 && t->opcode==9 && slot->ph106f_armed && slot->ph106f_base_valid &&
        t->polls==1 && t->tail_valid && t->tail_result==ESP_OK) {
        rb=1; n=28;
        memcpy(raw+16,t->poll,8); memcpy(raw+24,t->tail,4);
    } else if (len==64 && t->opcode==13 && t->ph107_ssr_allowed &&
               t->polls<=8 && t->polls>0 && t->ssr_poll_len==t->polls*8 &&
               t->ssr_tail_valid && t->ssr_tail_ret==ESP_OK) {
        rb=2; n=16+t->ssr_poll_len+80;
        memcpy(raw+16,t->ssr_polls,t->ssr_poll_len);
        memcpy(raw+16+t->ssr_poll_len,t->ssr_tail,80);
    } else if (len==8 && t->opcode==51 && t->ph107c_scr_allowed &&
               slot->ph107c_scr_valid && slot->ph107c_clock_valid &&
               t->polls<=32 && t->ssr_poll_len==t->polls*8 &&
               t->ssr_tail_valid && t->ssr_tail_ret==ESP_OK) {
        rb=1; n=16+t->ssr_poll_len+80;
        memcpy(raw+16,t->ssr_polls,t->ssr_poll_len);
        memcpy(raw+16+t->ssr_poll_len,t->ssr_tail,80);
    } else return false;
    t->ph107_rc=ph107_decode(raw,n,rb,len,decoded,&t->ph107_info);
    if (t->ph107_rc!=PH107_OK) return false;
    /* Keep the integration limited to the measured 1-bit-early signature.
     * Standalone parser supports more offsets; firmware does not yet. */
    if (t->ph107_info.response_bit!=55 || t->ph107_info.phase!=7)
        return false;
    if (len==16) {
        if (slot->ph106f_base_csd[3]!=0x32 || decoded[3]!=0x5a ||
            (decoded[0]>>6)!=1 || !(decoded[15]&1) ||
            sdspi_crc7(decoded,15)!=(decoded[15]>>1)) return false;
        for (unsigned j=0;j<15;j++)
            if(j!=3 && decoded[j]!=slot->ph106f_base_csd[j])return false;
        memcpy(t->csd,decoded,16);
        t->crc[0]=t->ph107_info.crc>>8;t->crc[1]=t->ph107_info.crc;
        t->csd_valid=true;t->recovered=true;
    } else if (len==8) {
        if(memcmp(decoded,slot->ph107c_scr,8)!=0)return false;
        memcpy(t->ssr_data,decoded,8);
        t->ssr_crc[0]=t->ph107_info.crc>>8;t->ssr_crc[1]=t->ph107_info.crc;
        t->ssr_data_valid=true;t->ph107c_scr_recovered=true;
    } else {
        memcpy(t->ssr_data,decoded,64);
        t->ssr_crc[0]=t->ph107_info.crc>>8;t->ssr_crc[1]=t->ph107_info.crc;
        t->ssr_data_valid=true;t->ph107_ssr_recovered=true;
    }
    memcpy(data,decoded,len);
    t->stage=9;
    return true;
}

static void ph107d_append(ph106d_trace_t *t,const uint8_t *p,size_t n)
{
    if(!t || !t->sector)return;
    ph107d_capture_t *s=t->sector;
    if(s->overflow || n>sizeof(s->bytes)-s->used){s->overflow=true;return;}
    memcpy(s->bytes+s->used,p,n);s->used+=n;
}

/* Only two previously read, byte-for-byte verified reference sectors.
 * Do not enable general sector recovery or multi-block reading. */
static bool ph107d2_recover(slot_info_t *slot, ph106d_trace_t *t, uint8_t *data, size_t len)
{
    if(!t || !t->sector || !t->sector_allowed || len!=512 || t->opcode!=17 ||
       t->stage!=4 || !slot->data_crc_enabled || !slot->ph107d_scr_ok ||
       !slot->ph107c_clock_valid || !t->initial_valid || t->initial_len!=16)
        return false;
    int idx=ph107d3_index(t->sector_lba);
    if(idx<0 || slot->ph107d_ref_count[idx]!=2)
        return false;
    ph107d_capture_t *s=t->sector;
    if(s->overflow || s->tail_ret!=ESP_OK || s->used!=16+t->polls*8+516 ||
       s->used>sizeof(s->bytes))return false;
    int actual=0;
    if(spi_device_get_actual_freq(slot->spi_handle,&actual)!=ESP_OK || actual!=40000)
        return false;
    uint8_t *decoded=malloc(512);
    if(!decoded)return false;
    ph107_result info={0};
    bool ok=ph107_decode(s->bytes,s->used,1,512,decoded,&info)==PH107_OK &&
            info.response_bit==55 && info.phase==7 &&
            memcmp(decoded,slot->ph107d_ref[idx],512)==0;
    if(ok){
        memcpy(data,decoded,512);
        s->recovered=true;s->decoded=info;t->stage=9;
        ++slot->ph107d_recover_count[idx];
    }
    free(decoded);
    return ok;
}

static void ph106g_dump_bytes(const uint8_t *p, unsigned n)
{
    for (unsigned i=0; i<n; i++) printf("%02x", (unsigned)p[i]);
}
static void ph106d_dump(int cmd, uint32_t arg, uint32_t len, int ret,
                       uint8_t r1, const ph106d_trace_t *t)
{
    printf("[PH106D WIRE] CMD%d arg=%08lx len=%lu stage=%d host=0x%x r1=%02x busy=0x%x polls=%u bad=%d extra=%u expected=%u initial=",
           cmd, (unsigned long)arg, (unsigned long)len, t->stage,
           (unsigned)ret, (unsigned)r1, (unsigned)t->busy, t->polls,
           t->bad, t->extra, t->expected);
    if (t->initial_valid) for (unsigned i=0; i<16; i++) printf("%02x", (unsigned)t->initial[i]);
    printf(" last_poll=");
    if (t->polls) for (unsigned i=0; i<8; i++) printf("%02x", (unsigned)t->poll[i]);
    printf("\n");
    if (t->opcode == 55 || t->opcode == 13 || t->opcode == 51) {
        printf("[PH106G SSR] CMD%d stage=%d initial_len=%u initial=", t->opcode, t->stage, t->initial_len);
        if (t->initial_valid) ph106g_dump_bytes(t->initial, t->initial_len);
        printf(" polls_raw=");
        ph106g_dump_bytes(t->ssr_polls, t->ssr_poll_len);
        printf(" tail_ret=0x%x tail=", (unsigned)t->ssr_tail_ret);
        if (t->ssr_tail_valid) ph106g_dump_bytes(t->ssr_tail, 80);
        printf(" data=");
        if (t->ssr_data_valid) ph106g_dump_bytes(t->ssr_data, t->opcode==51?8:64);
        printf(" crc=");
        if (t->ssr_data_valid) ph106g_dump_bytes(t->ssr_crc, 2);
        printf("\n");
    }
    if (t->opcode==51)
        printf("[PH107C2 CAPTURE] polls=%u recorded=%u complete=%d\n",
               t->polls,t->ssr_poll_len,t->ssr_poll_len==t->polls*8);
    if (t->ph107c_scr_recovered)
        printf("[PH107C SCR] recovered=1 original_match=1 crc16=%04x rbit=%u tokenbit=%u phase=%u\n",
               (unsigned)t->ph107_info.crc,(unsigned)t->ph107_info.response_bit,
               (unsigned)t->ph107_info.token_bit,t->ph107_info.phase);
    if (t->recovered || t->ph107_ssr_recovered)
        printf("[PH107A RECOVER] CMD%d rb=%d rbit=%u tokenbit=%u phase=%u crc16=%04x geometry=%s\n",
               t->opcode,t->recovered?1:2,(unsigned)t->ph107_info.response_bit,
               (unsigned)t->ph107_info.token_bit,t->ph107_info.phase,
               (unsigned)t->ph107_info.crc,t->recovered?"PASS":"NA");
    if (t->opcode == 9) {
        printf("[PH106E CSD] stage=%d tail_ret=0x%x tail=", t->stage, (unsigned)t->tail_result);
        if (t->tail_valid) for (unsigned i=0; i<4; i++) printf("%02x", (unsigned)t->tail[i]);
        printf(" data=");
        if (t->csd_valid) for (unsigned i=0; i<16; i++) printf("%02x", (unsigned)t->csd[i]);
        printf(" crc=");
        if (t->csd_valid) for (unsigned i=0; i<2; i++) printf("%02x", (unsigned)t->crc[i]);
        printf("\n");
    }
}

/// Functions to send out different kinds of commands
static esp_err_t start_command_read_blocks(slot_info_t *slot, sdspi_hw_cmd_t *cmd,
                                           uint8_t *data, uint32_t rx_length, bool need_stop_command, ph106d_trace_t *trace);

static esp_err_t start_command_write_blocks(slot_info_t *slot, sdspi_hw_cmd_t *cmd,
                                            const uint8_t *data, uint32_t tx_length, bool multi_block, bool stop_trans);

static esp_err_t start_command_default(slot_info_t *slot, int flags, sdspi_hw_cmd_t *cmd, ph106d_trace_t *trace);

typedef struct {
    ph107_window window;
    uint8_t *raw, *scratch;
    size_t raw_capacity;
    uint8_t stop_raw[160];
    unsigned count, data_calls, poll_calls, payload_calls;
    size_t used, stop_used, rbit, stop_rbit, stop_release_bit;
    int stream_status, data_err, stop_err;
    unsigned actual;
    bool command_attempted, reference_match, stop_r1_ok, busy_released;
    int64_t receive_us, verify_us, stop_us, spi_us, decode_us, compare_us, commit_us;
    int64_t token_spi_us,payload_spi_us,command_spi_us,raw_copy_us;
    size_t internal_free, internal_largest, psram_free, psram_largest;
    bool committed;
} ph107e1_capture;
static esp_err_t ph107e1_read(slot_info_t *slot, sdspi_hw_cmd_t *cmd, ph107e1_capture *cap, uint8_t *data);
static void ph107e1_dump(const ph107e1_capture *cap);
static esp_err_t shift_cmd_response(sdspi_hw_cmd_t *cmd, int sent_bytes);

static esp_err_t poll_busy(slot_info_t *slot, int timeout_ms, bool polling);

/// A few helper functions

/// Map handle to pointer of slot information
static slot_info_t* get_slot_info(sdspi_dev_handle_t handle)
{
    if ((uint32_t) handle < SOC_SPI_PERIPH_NUM) {
        return s_slots[handle];
    } else {
        return (slot_info_t *) handle;
    }
}

/// Store slot information (if possible) and return corresponding handle
static sdspi_dev_handle_t store_slot_info(slot_info_t *slot)
{
    /*
     * To be back-compatible, the first device of each bus will always be stored locally, and
     * referenced to by the handle `host_id`, otherwise the new API return the raw pointer to the
     * slot info as the handle, to save some static memory.
     */
    if (s_slots[slot->host_id] == NULL) {
        s_slots[slot->host_id] = slot;
        return slot->host_id;
    } else {
        return (sdspi_dev_handle_t)slot;
    }
}

/// Get the slot info for a specific handle, and remove the local reference (if exist).
static slot_info_t* remove_slot_info(sdspi_dev_handle_t handle)
{
    if ((uint32_t) handle < SOC_SPI_PERIPH_NUM) {
        slot_info_t* slot = s_slots[handle];
        s_slots[handle] = NULL;
        return slot;
    } else {
        return (slot_info_t *) handle;
    }
}

/// Set CS high for given slot
static void cs_high(slot_info_t *slot)
{
    if (slot->gpio_cs != GPIO_UNUSED) {
        gpio_set_level(slot->gpio_cs, 1);
    }
}

/// Set CS low for given slot
static void cs_low(slot_info_t *slot)
{
    if (slot->gpio_cs != GPIO_UNUSED) {
        gpio_set_level(slot->gpio_cs, 0);
    }
}

/// Return true if WP pin is configured and is set as per its polarity
static bool card_write_protected(slot_info_t *slot)
{
    if (slot->gpio_wp == GPIO_UNUSED) {
        return false;
    }
    return gpio_get_level(slot->gpio_wp) == (slot->gpio_wp_polarity ? 1 : 0);
}

/// Return true if CD pin is configured and is high
static bool card_missing(slot_info_t *slot)
{
    if (slot->gpio_cd == GPIO_UNUSED) {
        return false;
    }
    return gpio_get_level(slot->gpio_cd) == 1;
}

/// Get pointer to a block of DMA memory, allocate if necessary.
/// This is used if the application provided buffer is not in DMA capable memory.
static esp_err_t get_block_buf(slot_info_t *slot, uint8_t **out_buf)
{
    if (slot->block_buf == NULL) {
        slot->block_buf = heap_caps_malloc(SDSPI_BLOCK_BUF_SIZE, MALLOC_CAP_DMA);
        if (slot->block_buf == NULL) {
            return ESP_ERR_NO_MEM;
        }
    }
    *out_buf = slot->block_buf;
    return ESP_OK;
}

/// Clock out one byte (CS has to be high) to make the card release MISO
/// (clocking one bit would work as well, but that triggers a bug in SPI DMA)
static void release_bus(slot_info_t *slot)
{
    spi_transaction_t t = {
        .flags = SPI_TRANS_USE_RXDATA | SPI_TRANS_USE_TXDATA,
        .length = 8,
        .tx_data = {0xff}
    };
    spi_device_polling_transmit(slot->spi_handle, &t);
    // don't care if this failed
}

/// Clock out 80 cycles (10 bytes) before GO_IDLE command
static void go_idle_clockout(slot_info_t *slot)
{
    //actually we need 10, declare 12 to meet requirement of RXDMA
    uint8_t data[12];
    memset(data, 0xff, sizeof(data));
    spi_transaction_t t = {
        .length = 10 * 8,
        .tx_buffer = data,
        .rx_buffer = data,
    };
    spi_device_polling_transmit(slot->spi_handle, &t);
    // don't care if this failed
}

/**
 * (Re)Configure SPI device. Used to change clock speed.
 * @param slot Pointer to the slot to be configured
 * @param clock_speed_hz  clock speed, Hz
 * @return ESP_OK on success
 */
static esp_err_t configure_spi_dev(slot_info_t *slot, int clock_speed_hz)
{
    if (slot->spi_handle) {
        // Reinitializing
        spi_bus_remove_device(slot->spi_handle);
        slot->spi_handle = NULL;
    }
    spi_device_interface_config_t devcfg = {
        .clock_speed_hz = clock_speed_hz,
        .mode = 0,
        // For SD cards, CS must stay low during the whole read/write operation,
        // rather than a single SPI transaction.
        .spics_io_num = GPIO_NUM_NC,
        .queue_size = SDSPI_TRANSACTION_COUNT,
        .duty_cycle_pos = slot->duty_cycle_pos,
    };
    return spi_bus_add_device(slot->host_id, &devcfg, &slot->spi_handle);
}

esp_err_t sdspi_host_init(void)
{
    return ESP_OK;
}

static esp_err_t deinit_slot(slot_info_t *slot)
{
    esp_err_t err = ESP_OK;
    if (slot->spi_handle) {
        spi_bus_remove_device(slot->spi_handle);
        slot->spi_handle = NULL;
        free(slot->block_buf);
        slot->block_buf = NULL;
    }

    uint64_t pin_bit_mask = 0;
    if (slot->gpio_cs != GPIO_UNUSED) {
        pin_bit_mask |= BIT64(slot->gpio_cs);
    }
    if (slot->gpio_cd != GPIO_UNUSED) {
        pin_bit_mask |= BIT64(slot->gpio_cd);
    }
    if (slot->gpio_wp != GPIO_UNUSED) {
        pin_bit_mask |= BIT64(slot->gpio_wp);
    }
    if (slot->gpio_int != GPIO_UNUSED) {
        pin_bit_mask |= BIT64(slot->gpio_int);
        gpio_intr_disable(slot->gpio_int);
        gpio_isr_handler_remove(slot->gpio_int);
    }
    gpio_config_t config = {
        .pin_bit_mask = pin_bit_mask,
        .mode = GPIO_MODE_INPUT,
        .intr_type = GPIO_INTR_DISABLE,
    };
    if (pin_bit_mask != 0) {
        gpio_config(&config);
    }

    if (slot->semphr_int) {
        vSemaphoreDelete(slot->semphr_int);
        slot->semphr_int = NULL;
    }
    free(slot->ph107d_ref);
    free(slot);
    return err;
}

esp_err_t sdspi_host_remove_device(sdspi_dev_handle_t handle)
{
    //Get the slot info and remove the reference in the static memory (if used)
    slot_info_t* slot = remove_slot_info(handle);
    if (slot == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    deinit_slot(slot);
    return ESP_OK;
}

//only the slots locally stored can be deinit in this function.
esp_err_t sdspi_host_deinit(void)
{
    for (size_t i = 0; i < sizeof(s_slots) / sizeof(s_slots[0]); ++i) {
        slot_info_t* slot = remove_slot_info(i);
        //slot isn't used, skip
        if (slot == NULL) {
            continue;
        }

        deinit_slot(slot);
    }
    return ESP_OK;
}

/* Diagnostic-to-filesystem transition: no mutation until both original
 * multi-block probes and post-CMD17 checks passed. */
esp_err_t ph108_enable_fs(sdspi_dev_handle_t handle,uint32_t capacity){
    slot_info_t *s=get_slot_info(handle);int actual=0;
    if(!s||!s->ph107e1_closed||s->ph107e4_round!=2||s->ph107e2_post_pending||
       !s->ph107d_scr_ok||!s->data_crc_enabled||
       spi_device_get_actual_freq(s->spi_handle,&actual)!=ESP_OK||actual!=40000)
        return ESP_ERR_INVALID_STATE;
    if(capacity<=190)return ESP_ERR_INVALID_SIZE;
    s->ph108_capacity=capacity;
    s->ph108_fs_ready=true;
    printf("[PH108 FS] enabled=1 actual=40000 writes=locked\n");
    return ESP_OK;
}
bool ph108_fs_active(sdspi_dev_handle_t handle){slot_info_t *s=get_slot_info(handle);return s&&s->ph108_fs_ready;}
esp_err_t ph108_write_scope_begin(sdspi_dev_handle_t handle,uint32_t limit,uint32_t budget){
    slot_info_t *s=get_slot_info(handle);
    if(!s||!s->ph108_fs_ready||s->ph108_fs_fault||s->ph108_write_owner||
       limit!=s->ph108_capacity||limit!=125171712||budget==0||budget>256)return ESP_ERR_INVALID_STATE;
    s->ph108_write_limit=limit;s->ph108_writes_left=budget;
    s->ph108_write_owner=xTaskGetCurrentTaskHandle();
    return ESP_OK;
}
void ph108_write_fault(sdspi_dev_handle_t handle){
    slot_info_t *s=get_slot_info(handle);
    if(s){s->ph108_fs_fault=true;s->ph108_write_owner=NULL;s->ph108_writes_left=0;}
}
void ph108_write_scope_end(sdspi_dev_handle_t handle){
    slot_info_t *s=get_slot_info(handle);
    if(s){s->ph108_write_owner=NULL;s->ph108_writes_left=0;s->ph108_write_limit=0;}
}
esp_err_t sdspi_host_set_card_clk(sdspi_dev_handle_t handle, uint32_t freq_khz)
{
    slot_info_t *slot = get_slot_info(handle);
    if (slot == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    ESP_LOGD(TAG, "Setting card clock to %"PRIu32" kHz", freq_khz);
    if(freq_khz>20000 && freq_khz!=40000)return ESP_ERR_NOT_SUPPORTED;
    bool high=(freq_khz==40000);
    if(high){
        int previous=0;
        if(!slot->ph107d_scr_ok || !slot->ph107c_clock_valid || !slot->data_crc_enabled ||
           spi_device_get_actual_freq(slot->spi_handle,&previous)!=ESP_OK || previous!=20000)
            return ESP_ERR_INVALID_STATE;
        for(unsigned j=0;j<PH107D3_COUNT;j++)
            if(slot->ph107d_ref_count[j]!=2)return ESP_ERR_INVALID_STATE;
    }
    esp_err_t ret=configure_spi_dev(slot, freq_khz * 1000);
    int actual=0;
    esp_err_t fr=ret==ESP_OK?spi_device_get_actual_freq(slot->spi_handle,&actual):ret;
    slot->ph107c_clock_valid=(ret==ESP_OK && fr==ESP_OK && ((high && actual==40000) || (!high && slot->ph107_phase==3 && actual==20000)));
    printf("[PH107C CLOCK] requested=%u actual=%d set_err=0x%x freq_err=0x%x\n",
           (unsigned)freq_khz,actual,(unsigned)ret,(unsigned)fr);
    if(ret!=ESP_OK)return ret;
    if(fr!=ESP_OK)return fr;
    if((high && actual!=40000)||(!high && actual>20000))return ESP_ERR_INVALID_RESPONSE;
    return ESP_OK;
}

esp_err_t sdspi_host_get_real_freq(sdspi_dev_handle_t handle, int* real_freq_khz)
{
    slot_info_t *slot = get_slot_info(handle);
    if (slot == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    return spi_device_get_actual_freq(slot->spi_handle, real_freq_khz);
}

static void gpio_intr(void* arg)
{
    BaseType_t awoken = pdFALSE;
    slot_info_t* slot = (slot_info_t*)arg;
    xSemaphoreGiveFromISR(slot->semphr_int, &awoken);
    gpio_intr_disable(slot->gpio_int);
    if (awoken) {
        portYIELD_FROM_ISR();
    }
}

static inline int wait_for_miso_to_poll_busy_timeout_ms(int8_t wait_for_miso)
{
    static int default_timeout = 40; // default timeout in ms
    int ret;
    switch (wait_for_miso) {
    case -1:
        ret = 0; // no waiting
        break;
    case 0:
        ret = default_timeout;
        break;
    case 1 ... 127:
        ret = (int) wait_for_miso; // timeout in ms
        break;
    default:
        ret = default_timeout; // unsupported values (from -128 to -2), use default
        break;
    }
    assert(ret >= 0);
    return ret;
}

esp_err_t sdspi_host_init_device(const sdspi_device_config_t* slot_config, sdspi_dev_handle_t* out_handle)
{
    ESP_LOGD(TAG, "%s: SPI%d cs=%d cd=%d wp=%d wp_polarity:%d",
             __func__, slot_config->host_id + 1, slot_config->gpio_cs,
             slot_config->gpio_cd, slot_config->gpio_wp, slot_config->gpio_wp_polarity);

    slot_info_t* slot = (slot_info_t*)malloc(sizeof(slot_info_t));
    if (slot == NULL) {
        return ESP_ERR_NO_MEM;
    }
    *slot = (slot_info_t) {
        .host_id = slot_config->host_id,
        .gpio_cs = slot_config->gpio_cs,
        .duty_cycle_pos = slot_config->duty_cycle_pos,
        .poll_busy_start_command_timeout = wait_for_miso_to_poll_busy_timeout_ms(slot_config->wait_for_miso),
    };

    slot->ph107d_ref=heap_caps_malloc((size_t)PH107D3_COUNT*512,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
    if(!slot->ph107d_ref){free(slot);return ESP_ERR_NO_MEM;}
    // Attach the SD card to the SPI bus
    esp_err_t ret = configure_spi_dev(slot, SDMMC_FREQ_PROBING * 1000);
    if (ret != ESP_OK) {
        ESP_LOGD(TAG, "spi_bus_add_device failed with rc=0x%x", ret);
        goto cleanup;
    }

    // Configure CS pin
    gpio_config_t io_conf = {
        .intr_type = GPIO_INTR_DISABLE,
        .mode = GPIO_MODE_OUTPUT,
        .pin_bit_mask = 1ULL << slot_config->gpio_cs,
    };
    if (slot_config->gpio_cs != SDSPI_SLOT_NO_CS) {
        slot->gpio_cs = slot_config->gpio_cs;
    } else {
        slot->gpio_cs = GPIO_UNUSED;
    }

    if (slot->gpio_cs != GPIO_UNUSED) {
        ret = gpio_config(&io_conf);
        if (ret != ESP_OK) {
            ESP_LOGD(TAG, "gpio_config (CS) failed with rc=0x%x", ret);
            goto cleanup;
        }
        cs_high(slot);
    }

    // Configure CD and WP pins
    io_conf = (gpio_config_t) {
        .intr_type = GPIO_INTR_DISABLE,
        .mode = GPIO_MODE_INPUT,
        .pin_bit_mask = 0,
        .pull_up_en = GPIO_PULLUP_ENABLE
    };
    if (slot_config->gpio_cd != SDSPI_SLOT_NO_CD) {
        io_conf.pin_bit_mask |= (1ULL << slot_config->gpio_cd);
        slot->gpio_cd = slot_config->gpio_cd;
    } else {
        slot->gpio_cd = GPIO_UNUSED;
    }

    if (slot_config->gpio_wp != SDSPI_SLOT_NO_WP) {
        io_conf.pin_bit_mask |= (1ULL << slot_config->gpio_wp);
        slot->gpio_wp = slot_config->gpio_wp;
        slot->gpio_wp_polarity = slot_config->gpio_wp_polarity;
        if (slot->gpio_wp_polarity) {
            io_conf.pull_down_en = GPIO_PULLDOWN_ENABLE;
            io_conf.pull_up_en = GPIO_PULLUP_DISABLE;
        }
    } else {
        slot->gpio_wp = GPIO_UNUSED;
    }

    if (io_conf.pin_bit_mask != 0) {
        ret = gpio_config(&io_conf);
        if (ret != ESP_OK) {
            ESP_LOGD(TAG, "gpio_config (CD/WP) failed with rc=0x%x", ret);
            goto cleanup;
        }
    }

    if (slot_config->gpio_int != SDSPI_SLOT_NO_INT) {
        slot->gpio_int = slot_config->gpio_int;
        io_conf = (gpio_config_t) {
            .intr_type = GPIO_INTR_LOW_LEVEL,
            .mode = GPIO_MODE_INPUT,
            .pull_up_en = GPIO_PULLUP_ENABLE,
            .pin_bit_mask = (1ULL << slot_config->gpio_int),
        };
        ret = gpio_config(&io_conf);
        if (ret != ESP_OK) {
            ESP_LOGE(TAG, "gpio_config (interrupt) failed with rc=0x%x", ret);
            goto cleanup;
        }

        slot->semphr_int = xSemaphoreCreateBinary();
        if (slot->semphr_int == NULL) {
            ret = ESP_ERR_NO_MEM;
            goto cleanup;
        }

        gpio_intr_disable(slot->gpio_int);
        // 1. the interrupt is better to be disabled before the ISR is registered
        // 2. the semaphore MUST be initialized before the ISR is registered
        // 3. the gpio_int member should be filled before the ISR is registered
        ret = gpio_isr_handler_add(slot->gpio_int, &gpio_intr, slot);
        if (ret != ESP_OK) {
            ESP_LOGE(TAG, "gpio_isr_handle_add failed with rc=0x%x", ret);
            goto cleanup;
        }
    } else {
        slot->gpio_int = GPIO_UNUSED;
    }
    //Initialization finished, store the store information if possible
    //Then return corresponding handle
    *out_handle = store_slot_info(slot);
    return ESP_OK;
cleanup:
    if (slot->semphr_int) {
        vSemaphoreDelete(slot->semphr_int);
        slot->semphr_int = NULL;
    }
    if (slot->spi_handle) {
        spi_bus_remove_device(slot->spi_handle);
        slot->spi_handle = NULL;
    }
    free(slot->ph107d_ref);
    free(slot);
    return ret;
}

esp_err_t sdspi_host_start_command(sdspi_dev_handle_t handle, sdspi_hw_cmd_t *cmd, void *data,
                                   uint32_t data_size, int flags)
{
    slot_info_t *slot = get_slot_info(handle);
    if (slot == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (card_missing(slot)) {
        return ESP_ERR_NOT_FOUND;
    }
    if((slot->ph107e1_closed&&!slot->ph108_fs_ready)||slot->ph108_fs_fault)return ESP_ERR_INVALID_STATE;
    // save some parts of cmd, as its contents will be overwritten
    int cmd_index = cmd->cmd_index;
    uint32_t cmd_arg;
    memcpy(&cmd_arg, cmd->arguments, sizeof(cmd_arg));
    cmd_arg = __builtin_bswap32(cmd_arg);
    ESP_LOGV(TAG, "%s: slot=%i, CMD%d, arg=0x%08"PRIx32" flags=0x%x, data=%p, data_size=%"PRIu32" crc=0x%02x",
             __func__, handle, cmd_index, cmd_arg, flags, data, data_size, cmd->crc7);

    const bool fs=slot->ph108_fs_ready;
    const bool fs_multi=fs && cmd_index==18 && data_size>=1024 && data_size<=16384 && data_size%512==0 &&
        flags==(SDSPI_CMD_FLAG_DATA|SDSPI_CMD_FLAG_RSP_R1|SDSPI_CMD_FLAG_MULTI_BLK) &&
        (uint64_t)cmd_arg+data_size/512<=slot->ph108_capacity;
    const unsigned write_blocks=data_size/512;
    const bool fs_write=fs && data_size%512==0 &&
        ((cmd_index==24 && write_blocks==1 &&
          flags==(SDSPI_CMD_FLAG_DATA|SDSPI_CMD_FLAG_WRITE|SDSPI_CMD_FLAG_RSP_R1)) ||
         (cmd_index==25 && write_blocks>=2 && write_blocks<=16 && cmd_arg>=30655 &&
          flags==(SDSPI_CMD_FLAG_DATA|SDSPI_CMD_FLAG_WRITE|SDSPI_CMD_FLAG_RSP_R1|SDSPI_CMD_FLAG_MULTI_BLK))) &&
        slot->ph108_write_owner==xTaskGetCurrentTaskHandle() &&
        write_blocks<=slot->ph108_writes_left &&
        ((cmd_arg==64 && write_blocks==1)||cmd_arg>=95) &&
        (uint64_t)cmd_arg+write_blocks<=slot->ph108_write_limit;
    if(fs){
        int actual=0;
        if(spi_device_get_actual_freq(slot->spi_handle,&actual)!=ESP_OK||actual!=40000||!slot->data_crc_enabled)
            return ESP_ERR_INVALID_STATE;
        bool rd=cmd_index==17 && cmd_arg<slot->ph108_capacity && data_size==512 &&
            flags==(SDSPI_CMD_FLAG_DATA|SDSPI_CMD_FLAG_RSP_R1);
        bool status=cmd_index==13 && data_size==0 && flags==SDSPI_CMD_FLAG_RSP_R2;
        if(!rd&&!status&&!fs_write&&!fs_multi)return ESP_ERR_NOT_SUPPORTED;
    }
    if (!fs_write && ((flags & SDSPI_CMD_FLAG_WRITE) || cmd_index==24 || cmd_index==25 ||
        cmd_index==27 || cmd_index==28 || cmd_index==29 || cmd_index==32 ||
        cmd_index==33 || cmd_index==35 || cmd_index==36 || cmd_index==38 ||
        cmd_index==42 || cmd_index==56)) return ESP_ERR_NOT_SUPPORTED;
    ph106d_trace_t trace = {.bad = -1, .opcode = cmd_index};
    if (cmd_index == 0) {
        slot->ph106f_base_valid = false;
        slot->ph106f_armed = false;
        slot->ph107_phase = 0;
        slot->ph107c_scr_valid=false;
        slot->ph107c_clock_valid=false;
        slot->ph107d_scr_ok=false;
        memset(slot->ph107d_ref_count,0,sizeof(slot->ph107d_ref_count));
        memset(slot->ph107d_recover_count,0,sizeof(slot->ph107d_recover_count));
        slot->ph107d_seq=0;
    }
    /* One-shot pairing: only immediately following CMD55/ACMD13.
     * Do not change standalone CMD55 response or accept a write. */
    const bool expect_scr55 = slot->ph107_phase==3 && slot->ph107c_clock_valid &&
        cmd_index==55 && cmd_arg==0 && data_size==0 && flags==SDSPI_CMD_FLAG_RSP_R1;
    trace.ph107c_scr_allowed=slot->ph107_phase==4 && slot->ph107c_clock_valid &&
        cmd_index==51 && cmd_arg==0 && data_size==8 && flags==(SDSPI_CMD_FLAG_DATA|SDSPI_CMD_FLAG_RSP_R1);
    const bool expect55 = (slot->ph107_phase==1 || expect_scr55) && cmd_index==55 &&
                          cmd_arg==0 && data_size==0 && flags==SDSPI_CMD_FLAG_RSP_R1;
    trace.ph107_ssr_allowed = slot->ph107_phase==2 && cmd_index==13 &&
        cmd_arg==0 && data_size==64 && flags==(SDSPI_CMD_FLAG_DATA|SDSPI_CMD_FLAG_RSP_R2);
    slot->ph107_phase = 0;
    if (cmd_index != 9 || cmd_arg != 0 || data_size != 16)
        slot->ph106f_armed = false;
    const bool sector_on = !fs && cmd_index==17 && ph107d3_index(cmd_arg)>=0 && data_size==512 &&
        flags==(SDSPI_CMD_FLAG_DATA|SDSPI_CMD_FLAG_RSP_R1) && slot->ph107d_seq<642;
    if(!fs && cmd_index==17 && slot->ph107d_scr_ok && !sector_on)
        return ESP_ERR_NOT_SUPPORTED;
    const unsigned expected_blocks=slot->ph107e4_round==0?64:128;
    bool references_ready=true;
    for(unsigned j=0;j<expected_blocks;j++)
        if(slot->ph107d_ref_count[j]!=2)references_ready=false;
    const bool multi_probe=slot->ph107e4_round<2 && !slot->ph107e2_post_pending &&
        cmd_index==18 && cmd_arg==63 && data_size==expected_blocks*512 &&
        flags==(SDSPI_CMD_FLAG_DATA|SDSPI_CMD_FLAG_RSP_R1|SDSPI_CMD_FLAG_MULTI_BLK) &&
        slot->ph107d_scr_ok && slot->ph107c_clock_valid && references_ready &&
        memcmp(slot->ph107d_ref[0],slot->ph107d_ref[1],512)!=0;
    if(cmd_index==18&&!multi_probe&&!fs_multi)return ESP_ERR_NOT_SUPPORTED;
    const bool post_probe=slot->ph107e2_post_pending && cmd_index==17 &&
        cmd_arg==63 && data_size==512 && sector_on;
    if(slot->ph107e2_post_pending&&!post_probe){
        slot->ph107e1_closed=true;
        return ESP_ERR_INVALID_STATE;
    }
    if(!fs && slot->ph107e4_round>0&&!multi_probe&&!post_probe){
        slot->ph107e1_closed=true;
        return ESP_ERR_INVALID_STATE;
    }
    trace.sector_lba=cmd_arg;
    trace.sector_allowed=sector_on && slot->ph107d_scr_ok && slot->ph107c_clock_valid;
    const bool trace_on = sector_on || ((cmd_index == 9 || cmd_index == 6 || cmd_index == 13 || cmd_index == 51) &&
                          (flags & SDSPI_CMD_FLAG_DATA) && !(flags & SDSPI_CMD_FLAG_WRITE)) ||
                          (cmd_index == 55 && !(flags & SDSPI_CMD_FLAG_DATA));
    esp_err_t ret;
    ret = spi_device_acquire_bus(slot->spi_handle, portMAX_DELAY);
    if (ret != ESP_OK) {
        ESP_LOGD(TAG, "%s: spi_device_acquire_bus returned 0x%x", __func__, ret);
        return ret;
    }

    ret = poll_busy(slot, slot->poll_busy_start_command_timeout, true);
    trace.busy = ret;
    if (ret != ESP_OK && (ret != ESP_ERR_TIMEOUT || multi_probe || post_probe || fs)) {
        ESP_LOGD(TAG, "%s: poll_busy error=0x%x", __func__, ret);
        cs_high(slot);
        release_bus(slot);
        spi_device_release_bus(slot->spi_handle);
        return ret;
    }

    // For CMD0, clock out 80 cycles to help the card enter idle state,
    // *before* CS is asserted.
    if (cmd_index == MMC_GO_IDLE_STATE) {
        go_idle_clockout(slot);
    }
    // actual transaction
    ret = ESP_OK;

    if(sector_on){
        trace.sector=calloc(1,sizeof(*trace.sector));
        if(!trace.sector){
            cs_high(slot);release_bus(slot);spi_device_release_bus(slot->spi_handle);
            return ESP_ERR_NO_MEM;
        }
        trace.sector->seq=++slot->ph107d_seq;
    }
    ph107e1_capture *multi=NULL;
    bool fallback_used=false;
    if(multi_probe||fs_multi){
        multi=heap_caps_calloc(1,sizeof(*multi),MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT);
        if(multi){
            multi->count=fs_multi?data_size/512:expected_blocks;
            multi->raw_capacity=fs_multi?5000016u:16+(size_t)multi->count*1032;
            if(!fs_multi)multi->raw=heap_caps_malloc(multi->raw_capacity,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
            multi->scratch=heap_caps_malloc((size_t)multi->count*512,(fs_multi?MALLOC_CAP_INTERNAL:MALLOC_CAP_SPIRAM)|MALLOC_CAP_8BIT);
        }
        if(!multi||(!fs_multi&&!multi->raw)||!multi->scratch){
            if(multi){free(multi->raw);free(multi->scratch);free(multi);}
            cs_high(slot);release_bus(slot);spi_device_release_bus(slot->spi_handle);return ESP_ERR_NO_MEM;
        }
    }
    cs_low(slot);
    if(multi_probe||fs_multi){
        multi->internal_free=heap_caps_get_free_size(MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT);
        multi->internal_largest=heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT);
        multi->psram_free=heap_caps_get_free_size(MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
        multi->psram_largest=heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
        sdspi_hw_cmd_t original_cmd=*cmd;
        bool fallback_allowed=false;
        for(unsigned attempt=0;;attempt++){
            ret=ph107e1_read(slot,cmd,multi,data);
            if(ret==ESP_OK){
                if(fs_multi&&multi->window.peak_gap>PH107_STREAM_MAX_GAP_BITS)printf("[PH108F GAP] lba=%lu blocks=%u peak_bits=%u\n",(unsigned long)cmd_arg,multi->count,(unsigned)multi->window.peak_gap);
                if(attempt)printf("[PH108D RECOVERY] lba=%lu blocks=%u attempts=%u success=1\n",
                    (unsigned long)cmd_arg,multi->count,attempt+1);
                break;
            }
            if(!fs_multi)break;
            printf("[PH108D ERROR] lba=%lu blocks=%u attempt=%u rc=0x%x data=0x%x stop=0x%x stream=%d bad_block=%u bit=%u wire=%04x calc=%04x rbit=%u stop_rbit=%u idle=%u committed=%u\n",
               (unsigned long)cmd_arg,multi->count,attempt+1,(unsigned)ret,(unsigned)multi->data_err,(unsigned)multi->stop_err,
               multi->stream_status,multi->window.fail_block,(unsigned)multi->window.fail_bit,
               (unsigned)multi->window.fail_crc_wire,(unsigned)multi->window.fail_crc_calc,
               (unsigned)multi->rbit,(unsigned)multi->stop_rbit,multi->busy_released,multi->committed);
            bool decoder_error=(multi->stream_status==PH107_STREAM_CRC ||
                  multi->stream_status==PH107_STREAM_BAD || multi->stream_status==PH107_STREAM_GAP) &&
                 (multi->data_err==ESP_ERR_INVALID_CRC || multi->data_err==ESP_ERR_INVALID_RESPONSE ||
                  (multi->stream_status==PH107_STREAM_GAP&&multi->data_err==ESP_ERR_TIMEOUT));
            if(!ph108d_can_retry(attempt,fs_multi,multi->command_attempted,decoder_error,
                 multi->stop_err==ESP_OK,multi->stop_r1_ok,multi->busy_released,multi->committed)){
                fallback_allowed=attempt>=2&&decoder_error&&multi->command_attempted&&multi->stop_err==ESP_OK&&multi->stop_r1_ok&&multi->busy_released&&!multi->committed;
                break;
            }
            cs_high(slot);
            spi_transaction_t idle={.flags=SPI_TRANS_USE_TXDATA|SPI_TRANS_USE_RXDATA,.length=8,.tx_data={0xff}};
            esp_err_t idle_rc=spi_device_polling_transmit(slot->spi_handle,&idle);
            if(idle_rc!=ESP_OK){ret=idle_rc;break;}
            unsigned count=multi->count;size_t cap=multi->raw_capacity;uint8_t *scratch=multi->scratch;
            memset(scratch,0,(size_t)count*512);
            memset(multi,0,sizeof(*multi));multi->count=count;multi->raw_capacity=cap;multi->scratch=scratch;
            *cmd=original_cmd;
            cs_low(slot);
        }
        if(fs_multi && fallback_allowed && ret!=ESP_OK && multi->command_attempted &&
           multi->stop_err==ESP_OK && multi->stop_r1_ok && multi->busy_released &&
           !multi->committed && (multi->stream_status==PH107_STREAM_GAP ||
           multi->stream_status==PH107_STREAM_CRC || multi->stream_status==PH107_STREAM_BAD)){
            fallback_used=true;
            unsigned done=0;
            esp_err_t single_rc=ESP_OK;
            int64_t began=esp_timer_get_time();
            memset(multi->scratch,0,(size_t)multi->count*512);
            for(unsigned j=0;j<multi->count;j++){
                if(esp_timer_get_time()-began>=PH108G_TRANSACTION_US){single_rc=ESP_ERR_TIMEOUT;break;}
                cs_high(slot);
                spi_transaction_t idle={.flags=SPI_TRANS_USE_TXDATA|SPI_TRANS_USE_RXDATA,.length=8,.tx_data={0xff}};
                single_rc=spi_device_polling_transmit(slot->spi_handle,&idle);
                if(single_rc!=ESP_OK)break;
                sdspi_hw_cmd_t one;
                make_hw_cmd(17,cmd_arg+j,original_cmd.timeout_ms,&one);
                cs_low(slot);
                single_rc=start_command_read_blocks(slot,&one,multi->scratch+(size_t)j*512,512,false,NULL);
                if(single_rc!=ESP_OK||one.r1!=0){if(single_rc==ESP_OK)single_rc=ESP_ERR_INVALID_RESPONSE;break;}
                done++;
            }
            printf("[PH108G FALLBACK] lba=%lu requested=%u verified=%u rc=0x%x us=%u\n",
                (unsigned long)cmd_arg,multi->count,done,(unsigned)single_rc,(unsigned)(esp_timer_get_time()-began));
            if(single_rc==ESP_OK&&done==multi->count){
                memcpy(data,multi->scratch,(size_t)done*512);
                multi->window.staged=done;multi->committed=true;cmd->r1=0;ret=ESP_OK;
            }else ret=single_rc!=ESP_OK?single_rc:ESP_ERR_INVALID_RESPONSE;
        }
        if(!fs_multi){
            slot->ph107e2_post_pending=ret==ESP_OK;
            slot->ph107e1_closed=ret!=ESP_OK;
        }
    } else if (flags & SDSPI_CMD_FLAG_DATA) {
        const bool multi_block = flags & SDSPI_CMD_FLAG_MULTI_BLK;
        //send stop transmission token only when multi-block write and non-SDIO mode
        const bool stop_transmission = multi_block && !(flags & SDSPI_CMD_FLAG_RSP_R5);
        if (flags & SDSPI_CMD_FLAG_WRITE) {
            if(fs_write)slot->ph108_writes_left-=write_blocks;
            ret = start_command_write_blocks(slot, cmd, data, data_size, multi_block, stop_transmission);
        } else {
            ret = start_command_read_blocks(slot, cmd, data, data_size, stop_transmission, trace_on ? &trace : NULL);
        }
    } else {
        ret = start_command_default(slot, flags, cmd, trace_on ? &trace : NULL);
    }
    cs_high(slot);

    release_bus(slot);
    spi_device_release_bus(slot->spi_handle);
    if(multi){
        if(!fs_multi)ph107e1_dump(multi);
        else printf("[PH108A MULTI] lba=%lu blocks=%u actual=%u rc=0x%x receive_us=%u stop_us=%u commit_us=%u crc_blocks=%u committed=%u path=%s\n",
           (unsigned long)cmd_arg,multi->count,multi->actual,(unsigned)ret,(unsigned)multi->receive_us,(unsigned)multi->stop_us,(unsigned)multi->commit_us,multi->window.staged,multi->committed,fallback_used?"cmd17":"cmd18");
        memset(multi->scratch,0,(size_t)multi->count*512);
        free(multi->scratch);free(multi->raw);free(multi);
    }
    if (cmd_index == 9) {
        slot->ph106f_armed = false; /* exactly one CMD9 attempt */
        if (ret == ESP_OK && cmd->r1 == 0 && !trace.recovered &&
            trace.csd_valid && trace.csd[3] == 0x32 &&
            ph106f_valid_csd(trace.csd, trace.crc)) {
            memcpy(slot->ph106f_base_csd, trace.csd, 16);
            slot->ph106f_base_valid = true;
        }
    }
    if (cmd_index == 6 && cmd_arg == 0x80fffff1 && data_size == 64 &&
        ret == ESP_OK && cmd->r1 == 0 && slot->ph106f_base_valid)
        slot->ph106f_armed = true;
    if (ret==ESP_OK && cmd_index==9 && trace.recovered)
        slot->ph107_phase=1;
    if (ret==ESP_OK && expect55 && cmd->r1==1 && trace.initial_valid &&
        trace.initial_len==15) {
        bool exact=true;
        for (unsigned j=0;j<15;j++) {
            uint8_t expected=j==6?0xfe:(j==7?0x01:0xff);
            if(trace.initial[j]!=expected)exact=false;
        }
        if(exact)slot->ph107_phase=expect_scr55?4:2;
    }
    if(ret==ESP_OK && trace.ph107_ssr_recovered)slot->ph107_phase=3;
    if(ret==ESP_OK && cmd_index==51 && cmd_arg==0 && data_size==8 &&
       flags==(SDSPI_CMD_FLAG_DATA|SDSPI_CMD_FLAG_RSP_R1) &&
       !trace.ph107c_scr_recovered && !slot->ph107c_clock_valid &&
       slot->data_crc_enabled && cmd->r1==0 && trace.ssr_data_valid &&
       ph107_crc16(trace.ssr_data,8)==((uint16_t)trace.ssr_crc[0]<<8|trace.ssr_crc[1])) {
        memcpy(slot->ph107c_scr,trace.ssr_data,8);
        slot->ph107c_scr_valid=true;
        printf("[PH107C SCR] baseline=1 crc16=%04x data=", (unsigned)ph107_crc16(slot->ph107c_scr,8));
        ph106g_dump_bytes(slot->ph107c_scr,8);printf("\n");
    }
    if(ret==ESP_OK && trace.ph107c_scr_recovered)slot->ph107d_scr_ok=true;
    if (trace_on) ph106d_dump(cmd_index, cmd_arg, data_size, ret, cmd->r1, &trace);
    if(trace.sector){
        ph107d_capture_t *s=trace.sector;
        int actual=0;esp_err_t fr=spi_device_get_actual_freq(slot->spi_handle,&actual);
        int idx=ph107d3_index(cmd_arg);
        if(idx<0){free(s);return ESP_ERR_INVALID_RESPONSE;}
        if(ret==ESP_OK && trace.stage==8 && cmd->r1==0 && slot->data_crc_enabled &&
           fr==ESP_OK && actual==400 && !slot->ph107d_scr_ok &&
           !slot->ph106f_armed && slot->ph107d_ref_count[idx]<2){
            if(slot->ph107d_ref_count[idx]==0){
                memcpy(slot->ph107d_ref[idx],data,512);slot->ph107d_ref_count[idx]=1;
            }else if(memcmp(slot->ph107d_ref[idx],data,512)==0){
                slot->ph107d_ref_count[idx]=2;
            }else{
                slot->ph107d_ref_count[idx]=0;ret=ESP_ERR_INVALID_RESPONSE;
            }
            printf("[PH107D3 REF] lba=%lu verified=%u\n",(unsigned long)cmd_arg,slot->ph107d_ref_count[idx]);
        }
        if(ret==ESP_OK && trace.sector_allowed &&
           (fr!=ESP_OK || actual!=40000 || cmd->r1!=0 ||
            slot->ph107d_ref_count[idx]!=2 || memcmp(data,slot->ph107d_ref[idx],512)!=0)){
            ret=ESP_ERR_INVALID_RESPONSE;
        }
        if(s->recovered){
            printf("[PH107D3 RECOVER] lba=%lu count=%u crc16=%04x reference_match=1 rbit=%u tokenbit=%u phase=%u\n",
                   (unsigned long)cmd_arg,slot->ph107d_recover_count[idx],(unsigned)s->decoded.crc,
                   (unsigned)s->decoded.response_bit,(unsigned)s->decoded.token_bit,s->decoded.phase);
        }
        printf("[PH107E6B1 CAP] seq=%u limit=%u\n",s->seq,(unsigned)sizeof(s->bytes));
        printf("[PH107D SECTOR] seq=%u arg=%08lx stage=%d host=0x%x r1=%02x polls=%u raw_len=%u overflow=%d tail_ret=0x%x actual=%d freq_err=0x%x crc_enabled=%d\n",
               s->seq,(unsigned long)cmd_arg,trace.stage,(unsigned)ret,(unsigned)cmd->r1,trace.polls,s->used,s->overflow,(unsigned)s->tail_ret,actual,(unsigned)fr,slot->data_crc_enabled);
        for(unsigned off=0;off<s->used;off+=128){
            printf("[PH107D RAW] seq=%u offset=%u data=",s->seq,off);
            ph106g_dump_bytes(s->bytes+off,MIN(128u,s->used-off));printf("\n");
        }
        free(s);
    }

    if(post_probe){
        bool ok=ret==ESP_OK && cmd->r1==0 && memcmp(data,slot->ph107d_ref[0],512)==0;
        printf("[PH107E4 POST] blocks=%u lba=63 result=0x%x match=%d\n",
               expected_blocks,(unsigned)ret,ok);
        slot->ph107e2_post_pending=false;
        if(ok)++slot->ph107e4_round;
        slot->ph107e1_closed=!ok || slot->ph107e4_round==2;
        if(!ok && ret==ESP_OK)ret=ESP_ERR_INVALID_RESPONSE;
    }
    if(fs && (ret!=ESP_OK || cmd->r1!=0 || (cmd_index==13 && (cmd->response[0]&0xff)!=0))){
        slot->ph108_fs_fault=true;
        slot->ph108_write_owner=NULL;slot->ph108_writes_left=0;
        if(ret==ESP_OK)ret=ESP_ERR_INVALID_RESPONSE;
        printf("[PH108 FS] fault cmd=%d err=0x%x\n",cmd_index,(unsigned)ret);
    }
    if (ret != ESP_OK) {
        ESP_LOGD(TAG, "%s: cmd=%d error=0x%x", __func__, cmd_index, ret);
    } else {
        // Update internal state when some commands are sent successfully
        if (cmd_index == SD_CRC_ON_OFF) {
            slot->data_crc_enabled = (uint8_t) cmd_arg;
            ESP_LOGD(TAG, "data CRC set=%d", slot->data_crc_enabled);
        }
    }
    return ret;
}

static esp_err_t start_command_default(slot_info_t *slot, int flags, sdspi_hw_cmd_t *cmd, ph106d_trace_t *trace)
{
    size_t cmd_size = SDSPI_CMD_R1_SIZE;
    if ((flags & SDSPI_CMD_FLAG_RSP_R1) ||
            (flags & SDSPI_CMD_FLAG_NORSP) ||
            (flags & SDSPI_CMD_FLAG_RSP_R1B)) {
        cmd_size = SDSPI_CMD_R1_SIZE;
    } else if (flags & SDSPI_CMD_FLAG_RSP_R2) {
        cmd_size = SDSPI_CMD_R2_SIZE;
    } else if (flags & SDSPI_CMD_FLAG_RSP_R3) {
        cmd_size = SDSPI_CMD_R3_SIZE;
    } else if (flags & SDSPI_CMD_FLAG_RSP_R4) {
        cmd_size = SDSPI_CMD_R4_SIZE;
    } else if (flags & SDSPI_CMD_FLAG_RSP_R5) {
        cmd_size = SDSPI_CMD_R5_SIZE;
    } else if (flags & SDSPI_CMD_FLAG_RSP_R7) {
        cmd_size = SDSPI_CMD_R7_SIZE;
    }
    //add extra clocks to avoid polling
    cmd_size += (SDSPI_NCR_MAX_SIZE - SDSPI_NCR_MIN_SIZE);
    spi_transaction_t t = {
        .flags = 0,
        .length = cmd_size * 8,
        .tx_buffer = cmd,
        .rx_buffer = cmd,
    };
    if (trace) trace->stage = 1;
    esp_err_t ret = spi_device_polling_transmit(slot->spi_handle, &t);
    if (trace && ret == ESP_OK) {
        trace->initial_len = MIN(cmd_size, sizeof(trace->initial));
        memcpy(trace->initial, cmd, trace->initial_len);
        trace->initial_valid = true; trace->stage = 2;
    }
    if (cmd->cmd_index == MMC_STOP_TRANSMISSION) {
        /* response is a stuff byte from previous transfer, ignore it */
        cmd->r1 = 0xff;
    }
    if (ret != ESP_OK) {
        ESP_LOGD(TAG, "%s: spi_device_polling_transmit returned 0x%x", __func__, ret);
        return ret;
    }
    if (flags & SDSPI_CMD_FLAG_NORSP) {
        /* no (correct) response expected from the card, so skip polling loop */
        ESP_LOGV(TAG, "%s: ignoring response byte", __func__);
        cmd->r1 = 0x00;
    }
    // we have sent and received bytes with enough length.
    // now shift the response to match the offset of sdspi_hw_cmd_t
    ret = shift_cmd_response(cmd, cmd_size);
    if (trace && ret == ESP_OK) trace->stage = 8;
    if (ret != ESP_OK) {
        return ESP_ERR_TIMEOUT;
    }

    if (flags & SDSPI_CMD_FLAG_RSP_R1B) {
        ret = poll_busy(slot, cmd->timeout_ms, no_use_polling);
        if (ret != ESP_OK) {
            return ret;
        }
    }

    return ESP_OK;
}

// Wait until MISO goes high
static esp_err_t poll_busy(slot_info_t *slot, int timeout_ms, bool polling)
{
    if (timeout_ms < 0) {
        return ESP_ERR_INVALID_ARG;
    } else if (timeout_ms == 0) {
        return slot->ph108_fs_ready?ESP_ERR_INVALID_ARG:ESP_OK;
    }
    uint8_t t_rx;
    spi_transaction_t t = {
        .tx_buffer = &t_rx,
        .flags = SPI_TRANS_USE_RXDATA,  //data stored in rx_data
        .length = 8,
    };
    esp_err_t ret;

    int64_t t_end = esp_timer_get_time() + timeout_ms * 1000;
    int nonzero_count = 0;
    do {
        t_rx = SDSPI_MOSI_IDLE_VAL;
        t.rx_data[0] = 0;
        if (polling) {
            ret = spi_device_polling_transmit(slot->spi_handle, &t);
        } else {
            ret = spi_device_transmit(slot->spi_handle, &t);
        }
        if (ret != ESP_OK) {
            return ret;
        }
        if (slot->ph108_fs_ready ? t.rx_data[0]==0xff : t.rx_data[0]!=0) {
            if (++nonzero_count == 2) return ESP_OK;
        } else if(slot->ph108_fs_ready) nonzero_count=0;
    } while (esp_timer_get_time() < t_end);
    ESP_LOGD(TAG, "%s: timeout", __func__);
    return ESP_ERR_TIMEOUT;
}

// Wait for data token, reading 8 bytes at a time.
// If the token is found, write all subsequent bytes to extra_ptr,
// and store the number of bytes written to extra_size.
static esp_err_t poll_data_token(slot_info_t *slot, uint8_t *extra_ptr, size_t *extra_size, int timeout_ms, ph106d_trace_t *trace)
{
    uint8_t t_rx[8];
    spi_transaction_t t = {
        .tx_buffer = &t_rx,
        .rx_buffer = &t_rx,
        .length = sizeof(t_rx) * 8,
    };
    esp_err_t ret;
    int64_t t_end = esp_timer_get_time() + timeout_ms * 1000;
    do {
        if(trace && trace->sector && (trace->sector->overflow ||
           trace->sector->used>sizeof(trace->sector->bytes)-516-sizeof(t_rx))){
            trace->sector->overflow=true;
            return ESP_ERR_INVALID_SIZE;
        }
        memset(t_rx, SDSPI_MOSI_IDLE_VAL, sizeof(t_rx));
        ret = spi_device_polling_transmit(slot->spi_handle, &t);
        if (ret != ESP_OK) {
            return ret;
        }
        if (trace) {
            memcpy(trace->poll, t_rx, 8); ++trace->polls;
            ph107d_append(trace,t_rx,8);
            if ((trace->opcode == 13 || trace->opcode == 51) && trace->ssr_poll_len + 8 <= sizeof(trace->ssr_polls)) {
                memcpy(trace->ssr_polls + trace->ssr_poll_len, t_rx, 8);
                trace->ssr_poll_len += 8;
            }
        }
        bool found = false;
        for (size_t byte_idx = 0; byte_idx < sizeof(t_rx); byte_idx++) {
            uint8_t rd_data = t_rx[byte_idx];
            if (rd_data == TOKEN_BLOCK_START) {
                found = true;
                memcpy(extra_ptr, t_rx + byte_idx + 1, sizeof(t_rx) - byte_idx - 1);
                *extra_size = sizeof(t_rx) - byte_idx - 1;
                break;
            }
            if (rd_data != 0xff && rd_data != 0) {
                if (trace) {
                    trace->stage = 4; trace->bad = rd_data;
                    /* Read only: capture 32 more clocks before releasing CS.
                       Do not reinterpret the response or change the error. */
                    if (trace->opcode == 9) {
                        spi_transaction_t tail = {
                            .flags = SPI_TRANS_USE_RXDATA | SPI_TRANS_USE_TXDATA,
                            .length = 32,
                            .tx_data = {0xff, 0xff, 0xff, 0xff},
                        };
                        trace->tail_result = spi_device_polling_transmit(slot->spi_handle, &tail);
                        if (trace->tail_result == ESP_OK) {
                            memcpy(trace->tail, tail.rx_data, 4);
                            trace->tail_valid = true;
                        }
                    } else if(trace->sector) {
                        uint8_t *buf;
                        /* get_block_buf provides SDSPI_MAX_DATA_LEN+4 = 516 bytes. */
                        trace->sector->tail_ret=get_block_buf(slot,&buf);
                        if(trace->sector->tail_ret==ESP_OK){
                            memset(buf,0xff,516);
                            spi_transaction_t tail={.length=516*8,.tx_buffer=buf,.rx_buffer=buf};
                            trace->sector->tail_ret=spi_device_polling_transmit(slot->spi_handle,&tail);
                            if(trace->sector->tail_ret==ESP_OK)ph107d_append(trace,buf,516);
                        }
                    } else if (trace->opcode == 13 || trace->opcode == 51) {
                        uint8_t *buf;
                        trace->ssr_tail_ret = get_block_buf(slot, &buf);
                        if (trace->ssr_tail_ret == ESP_OK) {
                            memset(buf, 0xff, 80);
                            spi_transaction_t tail = {
                                .length = 80 * 8,
                                .tx_buffer = buf, .rx_buffer = buf,
                            };
                            trace->ssr_tail_ret = spi_device_polling_transmit(slot->spi_handle, &tail);
                            if (trace->ssr_tail_ret == ESP_OK) {
                                memcpy(trace->ssr_tail, buf, 80);
                                trace->ssr_tail_valid = true;
                            }
                        }
                    }
                }
                ESP_LOGD(TAG, "%s: received 0x%02x while waiting for data",
                         __func__, rd_data);
                return ESP_ERR_INVALID_RESPONSE;
            }
        }
        if (found) {
            return ESP_OK;
        }
    } while (esp_timer_get_time() < t_end);
    ESP_LOGD(TAG, "%s: timeout", __func__);
    return ESP_ERR_TIMEOUT;
}

// the r1 respond could appear 1-8 clocks after the command token is sent
// this function search for r1 in the buffer after 1 clocks to max 8 clocks
// then shift the data after R1, to match the definition of sdspi_hw_cmd_t.
static esp_err_t shift_cmd_response(sdspi_hw_cmd_t* cmd, int sent_bytes)
{
    uint8_t* pr1 = &cmd->r1;
    int ncr_cnt = 1;
    while (true) {
        if ((*pr1 & SD_SPI_R1_NO_RESPONSE) == 0) {
            break;
        }
        pr1++;
        if (++ncr_cnt > 8) {
            return ESP_ERR_NOT_FOUND;
        }
    }

    int copy_bytes = sent_bytes - SDSPI_CMD_SIZE - ncr_cnt;
    if (copy_bytes > 0) {
        memmove(&cmd->r1, pr1, copy_bytes);
    }

    return ESP_OK;
}

/**
 * Receiving one or more blocks of data happens as follows:
 * 1. send command + receive r1 response (SDSPI_CMD_R1_SIZE bytes total)
 * 2. keep receiving bytes until TOKEN_BLOCK_START is encountered (this may
 *    take a while, depending on card's read speed)
 * 3. receive up to SDSPI_MAX_DATA_LEN = 512 bytes of actual data
 * 4. receive 2 bytes of CRC
 * 5. for multi block transfers, go to step 2
 *
 * These steps can be done separately, but that leads to a less than optimal
 * performance on large transfers because of delays between each step.
 * For example, if steps 3 and 4 are separate SPI transactions queued one after
 * another, there will be ~16 microseconds of dead time between end of step 3
 * and the beginning of step 4. A delay between two blocking SPI transactions
 * in step 2 is even higher (~60 microseconds).
 *
 * To improve read performance the following sequence is adopted:
 * 1. Do the first transfer: command + r1 response + 8 extra bytes.
 *    Set pre_scan_data_ptr to point to the 8 extra bytes, and set
 *    pre_scan_data_size to 8.
 * 2. Search pre_scan_data_size bytes for TOKEN_BLOCK_START.
 *    If found, the rest of the bytes contain part of the actual data.
 *    Store pointer to and size of that extra data as extra_data_{ptr,size}.
 *    If not found, fall back to polling for TOKEN_BLOCK_START, 8 bytes at a
 *    time (in poll_data_token function). Deal with extra data in the same way,
 *    by setting extra_data_{ptr,size}.
 * 3. Receive the remaining 512 - extra_data_size bytes, plus 4 extra bytes
 *    (i.e. 516 - extra_data_size). Of the 4 extra bytes, first two will capture
 *    the CRC value, and the other two will capture 0xff 0xfe sequence
 *    indicating the start of the next block. Actual scanning is done by
 *    setting pre_scan_data_ptr to point to these last 2 bytes, and setting
 *    pre_scan_data_size = 2, then going to step 2 to receive the next block.
 *    When the final block is being received, the number of extra bytes is 2
 *    (only for CRC), because we don't need to wait for start token of the
 *    next block, and some cards are getting confused by these two extra bytes.
 *
 * With this approach the delay between blocks of a multi-block transfer is
 * ~95 microseconds, out of which 35 microseconds are spend doing the CRC check.
 * Further speedup is possible by pipelining transfers and CRC checks, at an
 * expense of one extra temporary buffer.
 */
static unsigned e1_bit(const uint8_t *p,size_t b){return (p[b/8]>>(7-b%8))&1u;}
static unsigned e1_byte(const uint8_t *p,size_t b){
    unsigned v=0;for(unsigned i=0;i<8;i++)v=(v<<1)|e1_bit(p,b+i);return v;
}
/* DMA slot buffer capacity 516. Never request more than 512 bytes.
 * The bounded planner preserves the terminal partial-byte rule. */
static esp_err_t e1_xfer(slot_info_t *slot,uint8_t *buf,size_t n,const uint8_t *command){
    if(!n || n>514 || n>SDSPI_BLOCK_BUF_SIZE || (command&&n<6))return ESP_ERR_INVALID_SIZE;
    memset(buf,0xff,n);if(command)memcpy(buf,command,6);
    spi_transaction_t t={.length=n*8,.tx_buffer=buf,.rx_buffer=buf};
    return spi_device_polling_transmit(slot->spi_handle,&t);
}
static esp_err_t ph107e1_read(slot_info_t *slot,sdspi_hw_cmd_t *cmd,ph107e1_capture *c,uint8_t *data){
    uint8_t *buf=NULL;
    int actual=0;
    int timeout=cmd->timeout_ms;
    c->stream_status=PH107_STREAM_STATE;
    c->stop_err=ESP_ERR_INVALID_STATE;
    c->data_err=spi_device_get_actual_freq(slot->spi_handle,&actual);
    c->actual=actual;
    if(c->data_err!=ESP_OK||actual!=40000||!slot->data_crc_enabled){
        c->data_err=ESP_ERR_INVALID_STATE;return c->data_err;
    }
    c->data_err=get_block_buf(slot,&buf);
    if(c->data_err!=ESP_OK)return c->data_err;
    int64_t t=esp_timer_get_time(),deadline=t+PH108G_TRANSACTION_US;
    ph108g_timer timer={0};
    c->command_attempted=true;
    int64_t phase_start=esp_timer_get_time();
    ++c->data_calls;
    c->data_err=e1_xfer(slot,buf,16,(const uint8_t*)cmd);
    c->command_spi_us=esp_timer_get_time()-phase_start;
    c->spi_us+=c->command_spi_us;
    phase_start=esp_timer_get_time();
    if(c->data_err==ESP_OK){
        if(c->raw){memcpy(c->raw,buf,16);}
        c->used=16;
        size_t b=48;
        while(b<120&&e1_bit(buf,b))++b;
        c->rbit=b;
        if((b!=55&&b!=56)||e1_byte(buf,b)!=0)c->data_err=ESP_ERR_INVALID_RESPONSE;
        else{
            size_t used=0;
            c->stream_status=ph107_window_init(&c->window,c->count,b+8,c->scratch,(size_t)c->count*512);
            if(c->stream_status==PH107_STREAM_MORE&&!c->raw){c->window.gap_limit=PH108G_PRODUCTION_GAP_GUARD_BITS;c->window.inner.gap_limit=PH108G_PRODUCTION_GAP_GUARD_BITS;}
            if(c->stream_status==PH107_STREAM_MORE)
                c->stream_status=ph107_window_feed(&c->window,buf,16,b+8,128-b-8,&used);
            c->decode_us+=esp_timer_get_time()-phase_start;
            while(c->stream_status==PH107_STREAM_MORE){
                int64_t now=esp_timer_get_time();
                if(now>deadline){c->data_err=ESP_ERR_TIMEOUT;break;}
                if(!c->raw&&!ph108g_wait(&timer,now,!c->window.inner.in_block)){
                    c->window.fail_block=c->window.staged+c->window.inner.completed;
                    c->window.fail_bit=c->window.inner.stream_bit;
                    c->stream_status=PH107_STREAM_GAP;c->data_err=ESP_ERR_TIMEOUT;break;
                }
                size_t n=ph107_boundary_transfer(&c->window.inner,16);
                if(!n){c->data_err=ESP_ERR_INVALID_STATE;break;}
                bool payload_phase=c->window.inner.in_block;
                if(payload_phase)++c->payload_calls;else ++c->poll_calls;
                if(n>c->raw_capacity-c->used){c->data_err=ESP_ERR_INVALID_SIZE;break;}
                phase_start=esp_timer_get_time();
                ++c->data_calls;
                c->data_err=e1_xfer(slot,buf,n,NULL);
                int64_t elapsed=esp_timer_get_time()-phase_start;
                c->spi_us+=elapsed;
                if(payload_phase)c->payload_spi_us+=elapsed;else c->token_spi_us+=elapsed;
                if(c->data_err!=ESP_OK)break;
                phase_start=esp_timer_get_time();
                if(c->raw){memcpy(c->raw+c->used,buf,n);}
                c->used+=n;
                c->raw_copy_us+=esp_timer_get_time()-phase_start;
                phase_start=esp_timer_get_time();
                c->stream_status=ph107_window_feed(&c->window,buf,n,0,n*8,&used);
                c->decode_us+=esp_timer_get_time()-phase_start;
                if((c->stream_status==PH107_STREAM_MORE && used!=n*8) ||
                   (c->stream_status==PH107_STREAM_READY && (used>n*8 || n*8-used>7))){
                    c->data_err=ESP_ERR_INVALID_RESPONSE;break;
                }
            }
            if(c->data_err==ESP_OK&&c->stream_status!=PH107_STREAM_READY)
                c->data_err=c->stream_status==PH107_STREAM_CRC?ESP_ERR_INVALID_CRC:ESP_ERR_INVALID_RESPONSE;
        }
    }
    c->receive_us=esp_timer_get_time()-t;
    if(!c->raw&&timer.peak>=1000)printf("[PH108G WAIT] peak_us=%u peak_bits=%u status=%d\n",(unsigned)timer.peak,(unsigned)c->window.peak_gap,c->stream_status);
    /* Regardless of data error, after CMD18 attempt send CMD12 while CS low.
     * Save the raw response, including the mandatory stuff byte.
     * Do not claim CMD12 success unless aligned R1 and idle are both seen. */
    t=esp_timer_get_time();
    sdspi_hw_cmd_t stop_cmd;
    make_hw_cmd(MMC_STOP_TRANSMISSION,0,timeout,&stop_cmd);
    c->stop_err=e1_xfer(slot,buf,16,(const uint8_t*)&stop_cmd);
    if(c->stop_err==ESP_OK){
        memcpy(c->stop_raw,buf,16);c->stop_used=16;
        /* Only the known command-response phase is considered. If CMD18 R1
         * was not validated, record stop bytes but don't qualify its status. */
        size_t b=c->rbit==55?55:56;
        while(b+8<=120 && e1_byte(c->stop_raw,b)==0xff)b+=8;
        c->stop_rbit=b;
        c->stop_r1_ok=(c->rbit==55||c->rbit==56)&&b+8<=120&&e1_byte(c->stop_raw,b)==0;
        if(c->stop_r1_ok){
            size_t pos=b+8;unsigned ones=0;
            while(c->stop_used<sizeof(c->stop_raw)){
                while(pos<c->stop_used*8){
                    ones=e1_bit(c->stop_raw,pos)?ones+1:0;
                    ++pos;
                    if(ones>=16){c->busy_released=true;c->stop_release_bit=pos;break;}
                }
                if(c->busy_released)break;
                c->stop_err=e1_xfer(slot,buf,1,NULL);
                if(c->stop_err!=ESP_OK)break;
                c->stop_raw[c->stop_used++]=buf[0];
            }
        }
        /* Qualify the observed CMD12 framing only; don't accept arbitrary
         * later zero bytes as a response. This is still a diagnostic gate. */
        if(c->stop_rbit!=c->rbit)c->stop_r1_ok=false;
        if(c->busy_released){
            for(size_t j=c->stop_release_bit;j<c->stop_used*8;j++)
                if(!e1_bit(c->stop_raw,j))c->busy_released=false;
        }
        if(c->stop_err==ESP_OK&&(!c->stop_r1_ok||!c->busy_released))
            c->stop_err=ESP_ERR_INVALID_RESPONSE;
    }
    c->stop_us=esp_timer_get_time()-t;
    t=esp_timer_get_time();
    if(c->data_err==ESP_OK&&c->stream_status==PH107_STREAM_READY){
        if(c->raw){
            c->reference_match=true;
            for(unsigned j=0;j<c->count;j++)
                if(memcmp(c->scratch+(size_t)j*512,slot->ph107d_ref[j],512)!=0)c->reference_match=false;
            if(!c->reference_match)c->data_err=ESP_ERR_INVALID_RESPONSE;
        }
    }
    c->compare_us=esp_timer_get_time()-t;
    c->verify_us=c->compare_us;
    cmd->r1=0xff;
    if(c->data_err!=ESP_OK)return c->data_err;
    if(c->stop_err!=ESP_OK)return c->stop_err;
    t=esp_timer_get_time();
    if(ph107_window_commit(&c->window,c->stop_r1_ok,c->busy_released,data,c->count*512)!=PH107_STREAM_READY)
        return ESP_ERR_INVALID_RESPONSE;
    c->commit_us=esp_timer_get_time()-t;
    c->verify_us+=c->commit_us;
    c->committed=true;cmd->r1=0;
    return ESP_OK;
}
static void ph107e1_dump(const ph107e1_capture *c){
    printf("[PH107E3 FAST] decoder=byte_crc_table_v1\n");
    printf("[PH107E5 PLAN] requested=%u poll_max=16 payload_max=514 calls=%u poll_calls=%u payload_calls=%u\n",
           c->count,c->data_calls,c->poll_calls,c->payload_calls);
    printf("[PH107E4 FRAME] requested=%u actual=%u attempted=%d data_err=0x%x stop_err=0x%x stream=%d blocks=%u rbit=%u raw_len=%u stop_len=%u match=%d stop_rbit=%u stop_r1_ok=%d busy_released=%d release_bit=%u receive_us=%u spi_us=%u decode_us=%u verify_us=%u stop_us=%u committed=%d\n",
           c->count,c->actual,c->command_attempted,(unsigned)c->data_err,(unsigned)c->stop_err,c->stream_status,c->window.staged,
           (unsigned)c->rbit,(unsigned)c->used,(unsigned)c->stop_used,c->reference_match,(unsigned)c->stop_rbit,c->stop_r1_ok,c->busy_released,(unsigned)c->stop_release_bit,(unsigned)c->receive_us,(unsigned)c->spi_us,(unsigned)c->decode_us,(unsigned)c->verify_us,(unsigned)c->stop_us,c->committed);
    printf("[PH107E6 WINDOW] requested=%u staged=%u scratch_bytes=%u raw_capacity=%u state_bytes=%u\n",
           c->count,c->window.staged,c->count*512,(unsigned)c->raw_capacity,(unsigned)sizeof(c->window));
    printf("[PH107E6B MEM] requested=%u refs_bytes=%u internal_free=%u internal_largest=%u psram_free=%u psram_largest=%u compare_us=%u commit_us=%u\n",
           c->count,(unsigned)(PH107D3_COUNT*512),(unsigned)c->internal_free,(unsigned)c->internal_largest,
           (unsigned)c->psram_free,(unsigned)c->psram_largest,(unsigned)c->compare_us,(unsigned)c->commit_us);
    printf("[PH107E6B3 TIMING] requested=%u command_spi_us=%u token_spi_us=%u payload_spi_us=%u raw_copy_us=%u\n",
           c->count,(unsigned)c->command_spi_us,(unsigned)c->token_spi_us,(unsigned)c->payload_spi_us,(unsigned)c->raw_copy_us);
    for(unsigned off=0;off<c->used;off+=128){
        printf("[PH107E4 RAW] requested=%u offset=%u data=",c->count,off);ph106g_dump_bytes(c->raw+off,MIN(128u,c->used-off));printf("\n");
    }
    for(unsigned off=0;off<c->stop_used;off+=128){
        printf("[PH107E4 STOP] requested=%u offset=%u data=",c->count,off);ph106g_dump_bytes(c->stop_raw+off,MIN(128u,c->stop_used-off));printf("\n");
    }
}

static esp_err_t start_command_read_blocks(slot_info_t *slot, sdspi_hw_cmd_t *cmd,
                                           uint8_t *data, uint32_t rx_length, bool need_stop_command, ph106d_trace_t *trace)
{
    spi_transaction_t t_command = {
        .length = (SDSPI_CMD_R1_SIZE + SDSPI_RESPONSE_MAX_DELAY) * 8,
        .tx_buffer = cmd,
        .rx_buffer = cmd,
    };
    if (trace) trace->stage = 1;
    esp_err_t ret = spi_device_polling_transmit(slot->spi_handle, &t_command);
    if (ret != ESP_OK) {
        return ret;
    }

    if (trace) { memcpy(trace->initial, cmd, 16); trace->initial_len = 16; trace->initial_valid = true; trace->stage = 2; ph107d_append(trace,(const uint8_t*)cmd,16); }
    uint8_t* cmd_u8 = (uint8_t*) cmd;
    size_t pre_scan_data_size = SDSPI_RESPONSE_MAX_DELAY;
    uint8_t* pre_scan_data_ptr = cmd_u8 + SDSPI_CMD_R1_SIZE;

    /* R1 response is delayed by 1-8 bytes from the request.
     * This loop searches for the response and writes it to cmd->r1.
     */
    while ((cmd->r1 & SD_SPI_R1_NO_RESPONSE) != 0 && pre_scan_data_size > 0) {
        cmd->r1 = *pre_scan_data_ptr;
        ++pre_scan_data_ptr;
        --pre_scan_data_size;
    }
    if (cmd->r1 & SD_SPI_R1_NO_RESPONSE) {
        ESP_LOGD(TAG, "no response token found");
        return ESP_ERR_TIMEOUT;
    }

    if(slot->ph108_fs_ready && (cmd->r1!=0||need_stop_command||rx_length!=512))return ESP_ERR_INVALID_RESPONSE;
    while (rx_length > 0) {
        size_t extra_data_size = 0;
        const uint8_t* extra_data_ptr = NULL;
        bool need_poll = true;

        for (size_t i = 0; i < pre_scan_data_size; ++i) {
            if (pre_scan_data_ptr[i] == TOKEN_BLOCK_START) {
                extra_data_size = pre_scan_data_size - i - 1;
                extra_data_ptr = pre_scan_data_ptr + i + 1;
                need_poll = false;
                break;
            }
        }

        if (need_poll) {
            // Wait for data to be ready
            if (trace) trace->stage = 3;
            ret = poll_data_token(slot, cmd_u8 + SDSPI_CMD_R1_SIZE, &extra_data_size, cmd->timeout_ms, trace);
            if (ret != ESP_OK) {
                if (ret == ESP_ERR_INVALID_RESPONSE && !need_stop_command &&
                    (ph107_recover(slot, trace, data, rx_length) ||
                     ph107d2_recover(slot, trace, data, rx_length))) {
                    cmd->r1 = 0;
                    if (trace->ph107_ssr_recovered) cmd->response[0]=0;
                    return ESP_OK;
                }
                return ret;
            }
            if (extra_data_size) {
                extra_data_ptr = cmd_u8 + SDSPI_CMD_R1_SIZE;
            }
        }

        // Arrange RX buffer
        size_t expected_data_size = MIN(rx_length, SDSPI_MAX_DATA_LEN);
        if (trace) { trace->stage = 5; trace->extra = extra_data_size; trace->expected = expected_data_size; }
        if (extra_data_size > expected_data_size) {
            ESP_LOGD(TAG, "%s: invalid extra data size %u (expected <= %u)", __func__, (unsigned)extra_data_size, (unsigned)expected_data_size);
            return ESP_ERR_INVALID_RESPONSE;
        }
        size_t will_receive = expected_data_size - extra_data_size;
        uint8_t* rx_data;
        ret = get_block_buf(slot, &rx_data);
        if (ret != ESP_OK) {
            return ret;
        }

        // receive actual data
        const size_t receive_extra_bytes = (rx_length > SDSPI_MAX_DATA_LEN) ? 4 : 2;
        memset(rx_data, 0xff, will_receive + receive_extra_bytes);
        spi_transaction_t t_data = {
            .length = (will_receive + receive_extra_bytes) * 8,
            .rx_buffer = rx_data,
            .tx_buffer = rx_data
        };

        if (trace) trace->stage = 6;
        ret = spi_device_transmit(slot->spi_handle, &t_data);
        if (ret != ESP_OK) {
            return ret;
        }

        ph107d_append(trace,rx_data,will_receive+receive_extra_bytes);
        // CRC bytes need to be received even if CRC is not enabled
        uint16_t crc = UINT16_MAX;
        memcpy(&crc, rx_data + will_receive, sizeof(crc));

        // Bytes to scan for the start token
        pre_scan_data_size = receive_extra_bytes - sizeof(crc);
        pre_scan_data_ptr = rx_data + will_receive + sizeof(crc);

        // Copy data to the destination buffer
        memcpy(data + extra_data_size, rx_data, will_receive);
        if (extra_data_size) {
            memcpy(data, extra_data_ptr, extra_data_size);
        }

        if (trace && trace->opcode == 9 && will_receive + extra_data_size == 16) {
            memcpy(trace->csd, data, 16);
            memcpy(trace->crc, rx_data + will_receive, 2);
            trace->csd_valid = true;
        }
        if (trace && trace->opcode == 13 && will_receive + extra_data_size == 64) {
            memcpy(trace->ssr_data, data, 64);
            memcpy(trace->ssr_crc, rx_data + will_receive, 2);
            trace->ssr_data_valid = true;
        }
        if (trace && trace->opcode == 51 && will_receive + extra_data_size == 8) {
            memcpy(trace->ssr_data,data,8);
            memcpy(trace->ssr_crc,rx_data+will_receive,2);
            trace->ssr_data_valid=true;
        }
        // compute CRC of the received data
        uint16_t crc_of_data = 0;
        if (slot->data_crc_enabled) {
            crc_of_data = sdspi_crc16(data, will_receive + extra_data_size);
            if (crc_of_data != crc) {
                if (trace) trace->stage = 7;
                ESP_LOGE(TAG, "data CRC failed, got=0x%04x expected=0x%04x", crc_of_data, crc);
                ESP_LOG_BUFFER_HEX(TAG, data, 16);
                return ESP_ERR_INVALID_CRC;
            }
        }

        if (trace) trace->stage = 8;
        data += will_receive + extra_data_size;
        rx_length -= will_receive + extra_data_size;
        extra_data_size = 0;
        extra_data_ptr = NULL;
    }

    if (need_stop_command) {
        // To end multi block transfer, send stop command and wait for the
        // card to process it
        sdspi_hw_cmd_t stop_cmd;
        make_hw_cmd(MMC_STOP_TRANSMISSION, 0, cmd->timeout_ms, &stop_cmd);
        ret = start_command_default(slot, SDSPI_CMD_FLAG_RSP_R1B, &stop_cmd, NULL);
        if (ret != ESP_OK) {
            return ret;
        }
        if (stop_cmd.r1 != 0) {
            ESP_LOGD(TAG, "%s: STOP_TRANSMISSION response 0x%02x", __func__, stop_cmd.r1);
        }
        ret = poll_busy(slot, cmd->timeout_ms, use_polling);
        if (ret != ESP_OK) {
            return ret;
        }
    }
    return ESP_OK;
}

/* For CMD53, we can send in byte mode, or block mode
 * The data start token is different, and cannot be determined by the length
 * That's why we need ``multi_block``.
 * It's also different that stop transmission token is not needed in the SDIO mode.
 */
static esp_err_t start_command_write_blocks(slot_info_t *slot, sdspi_hw_cmd_t *cmd,
                                            const uint8_t *data, uint32_t tx_length, bool multi_block, bool stop_trans)
{
    if (card_write_protected(slot)) {
        ESP_LOGW(TAG, "%s: card write protected", __func__);
        return ESP_ERR_INVALID_STATE;
    }
    if(slot->ph108_fs_ready && multi_block){uint8_t *pre=NULL;esp_err_t alloc=get_block_buf(slot,&pre);if(alloc!=ESP_OK)return alloc;}
    // Send the minimum length that is sure to get the complete response
    // SD cards always return R1 (1bytes), SDIO returns R5 (2 bytes)
    const int send_bytes = SDSPI_CMD_R5_SIZE + SDSPI_NCR_MAX_SIZE - SDSPI_NCR_MIN_SIZE;

    spi_transaction_t t_command = {
        .length = send_bytes * 8,
        .tx_buffer = cmd,
        .rx_buffer = cmd,
    };
    esp_err_t ret = spi_device_polling_transmit(slot->spi_handle, &t_command);
    if (ret != ESP_OK) {
        return ret;
    }

    // check if command response valid
    ret = shift_cmd_response(cmd, send_bytes);
    if (ret != ESP_OK) {
        ESP_LOGD(TAG, "%s: check_cmd_response returned 0x%x", __func__, ret);
        return ret;
    }

    if(slot->ph108_fs_ready && (cmd->r1!=0||tx_length%512||(!multi_block&&tx_length!=512)|| (multi_block&&(!stop_trans||tx_length<1024||tx_length>8192))))return ESP_ERR_INVALID_RESPONSE;
    if(slot->ph108_fs_ready && multi_block){
        uint8_t *buf=NULL;
        ret=get_block_buf(slot,&buf);
        if(ret!=ESP_OK)return ret;
        unsigned accepted=0,requested=tx_length/512;
        bool boundary=true;
        int64_t begin=esp_timer_get_time();
        for(unsigned i=0;i<requested;i++){
            buf[0]=TOKEN_BLOCK_START_WRITE_MULTI;
            memcpy(buf+1,data+(size_t)i*512,512);
            uint16_t crc=sdspi_crc16(data+(size_t)i*512,512);
            memcpy(buf+513,&crc,2);
            spi_transaction_t tx={.length=515*8,.tx_buffer=buf};
            boundary=false;
            ret=spi_device_polling_transmit(slot->spi_handle,&tx);
            if(ret!=ESP_OK)break;
            uint8_t rsp=0xff;
            int64_t until=esp_timer_get_time()+10000;
            do{
                spi_transaction_t tr={.length=8,.flags=SPI_TRANS_USE_TXDATA|SPI_TRANS_USE_RXDATA};
                tr.tx_data[0]=0xff;
                ret=spi_device_polling_transmit(slot->spi_handle,&tr);
                if(ret!=ESP_OK)break;
                rsp=tr.rx_data[0];
            }while(rsp==0xff&&esp_timer_get_time()<until);
            if(ret!=ESP_OK)break;
            if(!SD_SPI_DATA_RSP_VALID(rsp)){ret=ESP_ERR_INVALID_RESPONSE;break;}
            boundary=true;
            esp_err_t busy=poll_busy(slot,cmd->timeout_ms,true);
            if(busy!=ESP_OK){ret=busy;boundary=false;break;}
            if(SD_SPI_DATA_RSP(rsp)!=SD_SPI_DATA_ACCEPTED){
                ret=SD_SPI_DATA_RSP(rsp)==SD_SPI_DATA_CRC_ERROR?ESP_ERR_INVALID_CRC:ESP_FAIL;
                break;
            }
            accepted++;
        }
        esp_err_t stop=ESP_ERR_INVALID_STATE;
        if(boundary){
            uint8_t token[2]={TOKEN_BLOCK_STOP_WRITE_MULTI,0xff};
            spi_transaction_t st={.length=16,.tx_buffer=token};
            stop=spi_device_polling_transmit(slot->spi_handle,&st);
            if(stop==ESP_OK)stop=poll_busy(slot,cmd->timeout_ms,true);
        }
        printf("[PH108C CMD25] requested=%u accepted=%u boundary=%u stop=0x%x rc=0x%x us=%u\n",
            requested,accepted,boundary,(unsigned)stop,(unsigned)ret,(unsigned)(esp_timer_get_time()-begin));
        if(ret!=ESP_OK)return ret;
        if(stop!=ESP_OK)return stop;
        return accepted==requested?ESP_OK:ESP_ERR_INVALID_RESPONSE;
    }
    uint8_t start_token = multi_block ?
                          TOKEN_BLOCK_START_WRITE_MULTI : TOKEN_BLOCK_START;

    while (tx_length > 0) {
        // Write block start token
        spi_transaction_t t_start_token = {
            .length = sizeof(start_token) * 8,
            .tx_buffer = &start_token
        };
        ret = spi_device_polling_transmit(slot->spi_handle, &t_start_token);
        if (ret != ESP_OK) {
            return ret;
        }

        // Prepare data to be sent
        size_t will_send = MIN(tx_length, SDSPI_MAX_DATA_LEN);
        const uint8_t* tx_data = data;
        if (!esp_ptr_in_dram(tx_data)) {
            // If the pointer can't be used with DMA, copy data into a new buffer
            uint8_t* tmp;
            ret = get_block_buf(slot, &tmp);
            if (ret != ESP_OK) {
                return ret;
            }
            memcpy(tmp, tx_data, will_send);
            tx_data = tmp;
        }

        // Write data
        spi_transaction_t t_data = {
            .length = will_send * 8,
            .tx_buffer = tx_data,
        };
        ret = spi_device_transmit(slot->spi_handle, &t_data);
        if (ret != ESP_OK) {
            return ret;
        }

        // Write CRC and get the response in one transaction
        uint16_t crc = sdspi_crc16(data, will_send);
        const int size_crc_response = sizeof(crc) + 1;

        spi_transaction_t t_crc_rsp = {
            .length = size_crc_response * 8,
            .flags = SPI_TRANS_USE_TXDATA | SPI_TRANS_USE_RXDATA,
        };
        memset(t_crc_rsp.tx_data, 0xff, 4);
        memcpy(t_crc_rsp.tx_data, &crc, sizeof(crc));

        ret = spi_device_polling_transmit(slot->spi_handle, &t_crc_rsp);
        if (ret != ESP_OK) {
            return ret;
        }

        uint8_t data_rsp = t_crc_rsp.rx_data[2];
        if(slot->ph108_fs_ready && data_rsp==0xff){
            int64_t end=esp_timer_get_time()+10000;
            do{
                spi_transaction_t t_rsp={.length=8,.flags=SPI_TRANS_USE_TXDATA|SPI_TRANS_USE_RXDATA};
                t_rsp.tx_data[0]=0xff;
                ret=spi_device_polling_transmit(slot->spi_handle,&t_rsp);
                if(ret!=ESP_OK)return ret;
                data_rsp=t_rsp.rx_data[0];
            }while(data_rsp==0xff&&esp_timer_get_time()<end);
        }
        if (!SD_SPI_DATA_RSP_VALID(data_rsp)) {
            return ESP_ERR_INVALID_RESPONSE;
        }
        switch (SD_SPI_DATA_RSP(data_rsp)) {
        case SD_SPI_DATA_ACCEPTED:
            break;
        case SD_SPI_DATA_CRC_ERROR:
            return ESP_ERR_INVALID_CRC;
        case SD_SPI_DATA_WR_ERROR:
            return ESP_FAIL;
        default:
            return ESP_ERR_INVALID_RESPONSE;
        }

        // Wait for the card to finish writing data
        ret = poll_busy(slot, cmd->timeout_ms, no_use_polling);
        if (ret != ESP_OK) {
            return ret;
        }

        tx_length -= will_send;
        data += will_send;
    }

    if (stop_trans) {
        uint8_t stop_token[2] = {
            TOKEN_BLOCK_STOP_WRITE_MULTI,
            SDSPI_MOSI_IDLE_VAL
        };
        spi_transaction_t t_stop_token = {
            .length = sizeof(stop_token) * 8,
            .tx_buffer = &stop_token,
        };
        ret = spi_device_polling_transmit(slot->spi_handle, &t_stop_token);
        if (ret != ESP_OK) {
            return ret;
        }

        ret = poll_busy(slot, cmd->timeout_ms, use_polling);
        if (ret != ESP_OK) {
            return ret;
        }
    }

    return ESP_OK;
}

esp_err_t sdspi_host_io_int_enable(sdspi_dev_handle_t handle)
{
    //the pin and its interrupt is already initialized, nothing to do here.
    return ESP_OK;
}

//the interrupt will give the semaphore and then disable itself
esp_err_t sdspi_host_io_int_wait(sdspi_dev_handle_t handle, uint32_t timeout_ticks)
{
    slot_info_t* slot = get_slot_info(handle);
    //skip the interrupt and semaphore if the gpio is already low.
    if (gpio_get_level(slot->gpio_int) == 0) {
        return ESP_OK;
    }

    //clear the semaphore before wait
    xSemaphoreTake(slot->semphr_int, 0);
    //enable the interrupt and wait for the semaphore
    gpio_intr_enable(slot->gpio_int);
    BaseType_t ret = xSemaphoreTake(slot->semphr_int, timeout_ticks);
    if (ret == pdFALSE) {
        gpio_intr_disable(slot->gpio_int);
        return ESP_ERR_TIMEOUT;
    }
    return ESP_OK;
}

bool sdspi_host_check_buffer_alignment(int slot, const void *buf, size_t size)
{
    //for future-proof
    (void)slot;

    if (!buf || !size) {
        return ESP_FAIL;
    }

    //spi master driver will deal with the buffer alignment
    bool is_aligned = ((intptr_t)buf % 4 == 0) && (size % 4 == 0);

    return is_aligned;
}

/* PH108B dedicated new-file write test only, requested by user. */
bool ph108_physical_write_test_enabled(void){return false;}

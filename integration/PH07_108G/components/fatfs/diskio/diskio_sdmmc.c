/*
 * SPDX-FileCopyrightText: 2015-2025 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "diskio_impl.h"
#include "private_include/diskio_sdmmc_private.h"
#include "ffconf.h"
#include "ff.h"
#include "sdmmc_cmd.h"
#include "esp_log.h"
#include "esp_compiler.h"
#include <string.h>
#include "esp_heap_caps.h"
#include "esp_timer.h"
extern void ph108_write_fault(int handle);

static sdmmc_card_t* s_cards[FF_VOLUMES] = { NULL };
static bool s_disk_status_check_en[FF_VOLUMES] = { };

static const char* TAG = "diskio_sdmmc";

//Check if SD/MMC card is present
static DSTATUS ff_sdmmc_card_available(BYTE pdrv)
{
    sdmmc_card_t* card = s_cards[pdrv];
    assert(card);
    esp_err_t err = sdmmc_get_status(card);
    if (unlikely(err != ESP_OK)) {
        ESP_LOGE(TAG, "Check status failed (0x%x)", err);
        return STA_NOINIT;
    }
    return 0;
}

/**
*   ff_sdmmc_status() and ff_sdmmc_initialize() return STA_NOINIT when sdmmc_get_status()
*   fails. This error value is checked throughout the FATFS code.
*   Both functions return 0 on success.
*/
static DSTATUS ff_sdmmc_initialize (BYTE pdrv)
{
    return ff_sdmmc_card_available(pdrv);
}

static DSTATUS ff_sdmmc_status(BYTE pdrv)
{
    if (s_disk_status_check_en[pdrv]) {
        return ff_sdmmc_card_available(pdrv);
    }
    return 0;
}

static DRESULT ff_sdmmc_read (BYTE pdrv, BYTE* buff, DWORD sector, UINT count)
{
    sdmmc_card_t* card = s_cards[pdrv];
    assert(card);
    if(!count || (uint64_t)sector+count>card->csd.capacity)return RES_PARERR;
    esp_err_t err=ESP_OK;
    for(UINT i=0;i<count;){
        UINT n=count-i>32?32:count-i;
        err=sdmmc_read_sectors(card,buff+(size_t)i*512,(size_t)sector+i,n);
        if(err!=ESP_OK)break;
        i+=n;
    }
    if (unlikely(err != ESP_OK)) {
        ESP_LOGE(TAG, "sdmmc_read_blocks failed (0x%x)", err);
        return RES_ERROR;
    }
    return RES_OK;
}

static DRESULT ff_sdmmc_write (BYTE pdrv, const BYTE* buff, DWORD sector, UINT count)
{
    sdmmc_card_t* card = s_cards[pdrv];
    assert(card);
    if(!count || (uint64_t)sector+count>card->csd.capacity || (sector<95 && !(sector==64&&count==1)))return RES_PARERR;
    uint8_t *check=heap_caps_malloc(8192,MALLOC_CAP_DMA);
    if(!check)return RES_ERROR;
    esp_err_t err=ESP_OK;
    unsigned done=0;int64_t write_us=0,verify_us=0;
    for(UINT i=0;i<count;){
        const uint8_t *src=buff+(size_t)i*512;
        UINT n=(sector+i>=30655)?(count-i>16?16:count-i):1;
        int64_t t=esp_timer_get_time();
        err=sdmmc_write_sectors(card,src,(size_t)sector+i,n);
        write_us+=esp_timer_get_time()-t;
        t=esp_timer_get_time();
        if(err==ESP_OK)err=sdmmc_read_sectors(card,check,(size_t)sector+i,n);
        if(err==ESP_OK && memcmp(check,src,(size_t)n*512))err=ESP_ERR_INVALID_RESPONSE;
        verify_us+=esp_timer_get_time()-t;
        if(err!=ESP_OK){ph108_write_fault(card->host.slot);break;}
        done+=n;i+=n;
    }
    free(check);
    printf("[PH108B WRITE] lba=%lu requested=%u verified=%u write_us=%u verify_us=%u rc=0x%x\n",
        (unsigned long)sector,(unsigned)count,done,(unsigned)write_us,(unsigned)verify_us,(unsigned)err);
    if (unlikely(err != ESP_OK)) {
        ESP_LOGE(TAG, "sdmmc_write_blocks failed (0x%x)", err);
        return RES_ERROR;
    }
    return RES_OK;
}



static DRESULT ff_sdmmc_ioctl (BYTE pdrv, BYTE cmd, void* buff)
{
    sdmmc_card_t* card = s_cards[pdrv];
    assert(card);
    switch(cmd) {
        case CTRL_SYNC:
            return RES_OK;
        case GET_SECTOR_COUNT:
            *((DWORD*) buff) = card->csd.capacity;
            return RES_OK;
        case GET_SECTOR_SIZE:
            *((WORD*) buff) = card->csd.sector_size;
            return RES_OK;
        case GET_BLOCK_SIZE:
            return RES_ERROR;
#if FF_USE_TRIM
        case CTRL_TRIM:
            return RES_PARERR;
#endif //FF_USE_TRIM
    }
    return RES_ERROR;
}

void ff_sdmmc_set_disk_status_check(BYTE pdrv, bool enable)
{
    s_disk_status_check_en[pdrv] = enable;
}

void ff_diskio_register_sdmmc(BYTE pdrv, sdmmc_card_t* card)
{
    static const ff_diskio_impl_t sdmmc_impl = {
        .init = &ff_sdmmc_initialize,
        .status = &ff_sdmmc_status,
        .read = &ff_sdmmc_read,
        .write = &ff_sdmmc_write,
        .ioctl = &ff_sdmmc_ioctl
    };
    s_cards[pdrv] = card;
    s_disk_status_check_en[pdrv] = false;
    ff_diskio_register(pdrv, &sdmmc_impl);
}

BYTE ff_diskio_get_pdrv_card(const sdmmc_card_t* card)
{
    for (int i = 0; i < FF_VOLUMES; i++) {
        if (card == s_cards[i]) {
            return i;
        }
    }
    return 0xff;
}

BYTE ff_diskio_get_pdrv_cnt_card(const sdmmc_card_t* card)
{
    BYTE num = 0;
    for (int i = 0; i < FF_VOLUMES; i++) {
        if (card == s_cards[i]) {
            num += 1;
        }
    }
    return num;
}

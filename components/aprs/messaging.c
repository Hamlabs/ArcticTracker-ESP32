
/* 
 * Copyright (C) 2026 Øyvind Hanssen, LA7ECA
 * 
 * Arctic Tracker - Messaging
 *
 * Arctic Tracker is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * This software is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
 * GNU General Public License for more details: 
 * <https://www.gnu.org/licenses/>.
 */



#include <stdlib.h>
#include "defines.h"
#include "config.h"
#include "ax25.h"
#include "hdlc.h"
#include "system.h"
#include "aprs.h"
#include "fbuf.h"
#include "gui.h"
#include "dupcheck.h"
#include "esp_rom_md5.h"
#include "mbedtls/base64.h"
#include "encryption.h"
#include "msgmap.h"



   
#define TYPE_MSG ':'
#define TYPE_3RDPARTY '}'
#define MAX_MSG_LEN 239
#define MAX_CONTENT_LEN 104

#define STACK_MSG 4200
#define TAG "messaging"
   
#define NO_ACK 0
#define REJ    -1
#define ACK    1
   
   
static FBQ msg;
static bool msg_on = false;
static uint8_t subscription;

static void msg_receive (void *arg);

static dupcheck_t *msgids_acked, *msgids_rejected; 




void msg_init()
{
    fbq_init(&msg, HDLC_DECODER_QUEUE_SIZE);
    msg_activate(true);
    msgids_acked = dupcheck_create(100);
    msgids_rejected = dupcheck_create(100);
}





/******************************************************************************
 * Activate/deactivate messaging
 ******************************************************************************/

void msg_activate(bool m)
{ 
    /* Start if not on already */
    bool tstart = m && !msg_on;
   
    /* Stop if not stopped already */
    bool tstop = !m && msg_on;
   
    msg_on = m;
   
    if (tstart) {
        FBQ* mq = (msg_on? &msg : NULL);
        
        subscription = APRS_SUBSCRIBE_RX(mq);
        xTaskCreate(&msg_receive, "Message receiver", 
            STACK_MSG, NULL, NORMALPRIO, NULL);
    }
    
    if (tstop) {
        fbq_signal(&msg, SRC_RX);
        APRS_UNSUBSCRIBE_RX(subscription);
    }
}



/******************************************************************************
 * Send ack or rej message
 ******************************************************************************/

void msg_sendack(char* to, char* msgid, bool accept) {
    FBUF packet;    
    char from[16], dest[16], dbuf[75];
    fbq_t* outframes = APRS_GET_ENCODER_QUEUE();

    sleepMs(100);
    get_str_param("MYCALL", from, 10, "NOCALL");
    get_str_param("DEST", dest, 10, DFL_DEST);       
    get_str_param("DIGIPATH", dbuf, 70, "");

    fbuf_new(&packet, SRC_USER);
    ax25_aprs_header(&packet, from, dest, dbuf);
    char buf[16];
    sprintf(buf, ":%-9s:%s%s", to, (accept ? "ack" : "rej"), msgid); 
    fbuf_putstr(&packet, buf );                            
    fbq_put(outframes, packet); 
    sleepMs(10);
    dupcheck_add( (accept==ACK? msgids_acked : msgids_rejected), msgid);
}



/***********************************************************************************
 * MD5 hash based on ROM implementation
 ***********************************************************************************/

static bool md5_checkmac(const char* mac, const char* sender, const char* recipient, 
                         const char* content, const char* msgid) 
{
    char key[129];
    get_str_param("CRYPTO.KEY", key, 128, DFL_CRYPTO_KEY);
    
    uint8_t digest[16];
    md5_context_t ctx;
    esp_rom_md5_init(&ctx);
    esp_rom_md5_update(&ctx, (const uint8_t *)key, strlen(key));
    esp_rom_md5_update(&ctx, (const uint8_t *)sender, strlen(sender));
    esp_rom_md5_update(&ctx, (const uint8_t *)recipient, strlen(recipient));
    esp_rom_md5_update(&ctx, (const uint8_t *)content, strlen(content));
    esp_rom_md5_update(&ctx, (const uint8_t *)msgid, strlen(msgid));
    esp_rom_md5_final(digest, &ctx);

    // Print as a 32-character base64 string
    char b64dig[33];
    size_t out_len = 0;

    int ret = mbedtls_base64_encode((unsigned char*) b64dig, 32, &out_len, digest, sizeof(digest));
    if (ret == 0) 
        return (strncmp(mac, b64dig, 8) == 0);
    else 
        return false;
}




/**
 * Increments or decrements a non-negative integer string in place.
 * Returns true on success, or false if trying to decrement "0".
 */

static bool step_num_str(char* buf, char *num_str, bool increment) {
    if (!num_str || num_str[0] == '\0') return false;
    strcpy(buf, num_str);
    int len = strlen(buf);
    int i = len - 1;

    if (increment) {
        // Propagate carry from right to left
        while (i >= 0 && buf[i] == '9') {
            buf[i] = '0';
            i--;
        }

        if (i >= 0) 
            buf[i]++;
        else {
            // All digits were '9' (e.g., "99" -> "100")
            memmove(buf + 1, buf, len + 1);
            buf[0] = '1';
        }
    } else {
        if (strcmp(buf, "0") == 0) return false;

        // Propagate borrow from right to left
        while (i >= 0 && buf[i] == '0') {
            buf[i] = '9';
            i--;
        }
        buf[i]--;

        // Strip leading zero if length shrank (e.g., "100" -> "099" -> "99")
        if (buf[0] == '0' && len > 1) 
            memmove(buf, buf + 1, len);
    }
    return true;
}



/********************************************************************************
 * Read a text from a fbuf that ends with 'end' or 'end2'. 
 * May be moved to fbuf.c 
 ********************************************************************************/

static char readText(FBUF* frame, char end, char end2, size_t limit, char *buf) {
    buf[0] = '\0';
    int i=0;
    char c = '\0';
    for (i=0; i<limit&&!fbuf_eof(frame); i++) {
        c = fbuf_getChar(frame);
        if (c==end || c==end2)
            break;
        buf[i] = c;
    }
    buf[i] = '\0';
    return c;
}



/***********************************************************************************
 * Read recipient callsign 
 ***********************************************************************************/

static void get_recipient(char* msgto, FBUF* frame) {
    readText(frame, ':', ':', 9, msgto);
    
    /* Replace padding with null */
    for (uint8_t i = strlen(msgto)-1; msgto[i] == ' '; i--)
        msgto[i] = '\0';
}




/*************************************************************************************
 * Handle the content of message. This can be a command, e.g. "MSG"
 *************************************************************************************/
     
static int8_t handle_content(char* from, char* content) {
    if (strncmp(content, "MSG", 3) == 0) {
        int ulen = strcspn(content, "@");
        char* uid = content+4;
        char* msg = strchr(content+4, (int) ' ');
        char buf[128];
        content[ulen]= '\0';
        snprintf(buf, MAX_CONTENT_LEN, "%s: %s", uid, msg); 
        msg_show(from, buf);
        return ACK;
    }
    else
        return REJ;
}


/***********************************************************************************
 * Handle encrypted message
 ***********************************************************************************/

static int8_t handle_encrypted(char* from, char* to, char* msgid, char* input) {
    /* Content is base64 encoded ciphertext */
    ESP_LOGI(TAG, "Encrypted msg: '%s': '%s'", msgid, input);
    char* content = input;
    char* tmp = NULL;
    size_t csize = strlen(content);
    char x_msgid[8];
    bool ack_x_msgid = false;
    
    if (content[0] == ';') {
        /* Last part of a splitted message: */
        /* Has a first part arrived? */
        ESP_LOGI(TAG, "Split message. Last part: '%s'", msgid);
        step_num_str(x_msgid, msgid, false);
        msg_rec_t *prev = msgmap_get(x_msgid); 
        if (prev != NULL) {
            /* 
             * if first part has arrived, reconstruct and continue with decryption 
             * using the first msgid 
             */
            msgid = x_msgid;
            csize = csize + strlen(prev->content) - 2;
            char *tmp = malloc(csize+1);
            strcpy(tmp, prev->content);
            tmp[strlen(tmp)-1] = '\0';
            strcat(tmp, content+1);
            content = tmp;
            ack_x_msgid = true;
            msgmap_remove(x_msgid);
        }
        else {
            /* Save it and ack it */
            msgmap_put(msgid, content);
            return ACK;
        }
    }
    else if (content[csize-1] == ';') {
        /* First part of a splitted message: */
        /* Has the last part arrived? */
        ESP_LOGI(TAG, "Split message. First part: '%s'", msgid);
        step_num_str(x_msgid, msgid, true);
        msg_rec_t *next = msgmap_get(x_msgid); 
        if (next != NULL) {
             /* 
              * If the last part has arrived already, reconstruct and 
              * continue with decryption 
              */
            csize = csize + strlen(next->content) - 2;
            char *tmp = malloc(csize+1);
            strcpy(tmp, content);
            tmp[strlen(tmp)-1] = '\0';
            strcat(tmp, next->content+1);
            content = tmp;
            msgmap_remove(x_msgid);
        }
        else {
            /* Save it and don't ack it */
            msgmap_put(msgid, content);
            return NO_ACK;
        }
    }
        
    /* Do the decryption and handling of content */
    char *res = malloc(csize);
    bool ret = false; 
    char retval = sec_decryptB64(res, content, csize, msgid, true);
    if (retval == 0) 
        ret = handle_content(from, res);
    else
        ESP_LOGI(TAG, "Decryption error: %d", retval);
        
    free(res);
    if (tmp != NULL)
        free(tmp);
    if (ack_x_msgid) {
        msg_sendack(from, x_msgid, ret);
        return ACK;
    }
    return ret;
}




/***********************************************************************************
 * Handle authenticated message
 ***********************************************************************************/

static int8_t handle_authenticated(char* from, char* to, char* msgid, char* mac, char* content) {
    /*
     * Generate a MD5 checksum and compare with the mac given
     */
    ESP_LOGI(TAG, "Authenticated msg: %s: %s mac=%s", from, msgid, mac);
    if (md5_checkmac(mac, from, to, content, msgid)) {
        ESP_LOGI(TAG, "Msg authentication sucess: %s", msgid);
        return handle_content(from, content);
    }
    else {
        ESP_LOGI(TAG, "Msg authentication failed: %s", msgid);
        return REJ;
    }
}



/******************************************************************************
 *  Handle acked incoming message
 ******************************************************************************/

static void handle_acked(FBUF* frame, char* from, char* dest, char* msgto, char* msgid, char* content) {
    /* Use 2 dupcheckers. One for acked and one for rejected messages */
    if (dupcheck_exists(msgids_acked, msgid)) {
        msg_sendack(from, msgid, true);
        return;
    }
    if (dupcheck_exists(msgids_rejected, msgid)) {
        msg_sendack(from, msgid, false);
        return;
    }
    ESP_LOGI(TAG, "Handle acked: %s", msgid);
    
    int len = strlen(content);
    int8_t accept = REJ;
    
    if (strncmp(dest, "APPSE1", 6) == 0)
        accept = handle_encrypted(from, msgto, msgid, content);
    else if (content[len-9] == '#') {
        /* MD5 MAC authentication */
        char* mac = content + len - 8;
        content[len-9] = '\0';
        accept = handle_authenticated(from, msgto, msgid, mac, content);
    }
    
    /* Send and register the ack/rej response */
    if (accept != NO_ACK)
        msg_sendack(from, msgid, accept==ACK);
}



/******************************************************************************
 *  Handle incoming message
 ******************************************************************************/

static void handle_messsage(FBUF* frame, char* from, char* dest) {
    char msgto[10];
    char content[MAX_MSG_LEN+1]; 
    char seqno[6];
    char mycall[11];
    get_str_param("MYCALL", mycall, 10, DFL_MYCALL); 
    
    /* Return if recipient is not MYCALL */
    get_recipient(msgto, frame);
    if (strcmp(msgto, mycall) != 0)
        return;
    
    fbuf_getChar(frame); 
    readText(frame, '{', 0, MAX_MSG_LEN, content);
    readText(frame, ' ', '\n', 4, seqno);
    if (strlen(seqno) > 0) 
        handle_acked(frame, from, dest, msgto, seqno, content);
    else {
        ESP_LOGI(TAG, "Message received from: %s: %s", from, content);
        msg_show(from, content);
    }
}
  


/******************************************************************************
 * handle incoming 3rd party APRS packet
 ******************************************************************************/

static void handle_3drparty(FBUF* frame) {
    char from[16]; 
    char dest[16];
    char digis[100];
    dest[0] = 0;
    digis[0] = 0;
    
    if (readText(frame, '>', ':', 16, from) == '>')
        if (readText(frame, ',', ':', 16, dest) == ',')
            if (readText(frame, ':', 0, 100, digis) == ':')
    if (dest[0] == 0)
        return;
    
    /* Is content of packet a message? */
    char c = fbuf_getChar(frame);
    if (c == TYPE_MSG) 
        handle_messsage(frame, from, dest);
}



/******************************************************************************
 *  Message receiver thread
 ******************************************************************************/

static void msg_receive (void *arg)
{
    (void) arg; 
    ESP_LOGI(TAG, "Starting message receive thread");
    while (msg_on)
    {
        /* Wait for frame and then to AFSK decoder/encoder 
         * is not running. 
         */
        FBUF frame = fbq_get(&msg);
        if (!fbuf_empty(&frame)) {
            fbuf_reset(&frame);
            addr_t to, from;
            addr_t digis[7];
            uint8_t ctrl;
            uint8_t pid;
            uint8_t ndigis = ax25_decode_header(&frame, &from, &to, digis, &ctrl, &pid);

            if (ctrl==FTYPE_UI) {
                char fromstr[16];
                char dest[16];
                char c = fbuf_getChar(&frame);
                addr2str(fromstr, &from);
                addr2str(dest, &to);
                
                if (c == TYPE_MSG) 
                    handle_messsage(&frame, fromstr, dest);
                else if (c == TYPE_3RDPARTY)
                    handle_3drparty(&frame);
            }
        }
    
        /* And dispose the frame. Note that also an empty frame should be disposed! */
        fbuf_release(&frame);    
    }
  
    sleepMs(100);
    vTaskDelete(NULL);
}



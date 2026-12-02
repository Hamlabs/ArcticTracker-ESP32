/* 
 * Copyright (C) 2026 Øyvind Hanssen, LA7ECA
 *
 * Arctic Tracker - Encryption stuff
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


#include <string.h>
#include "encryption.h"
#include "esp_log.h"
#include "micro_aes.h"
#include "mbedtls/base64.h"
#include "base91.h"
#include "config.h"
#include "esp_random.h"
#include "mbedtls/pkcs5.h"
#include "mbedtls/sha256.h"
#include "mbedtls/base64.h"
#include "mbedtls/md.h"
#include "mbedtls/platform.h"


#define SHA256_SIZE 32
#define SHA256_B64_SIZE 44
#define HMAC_SHA256_SIZE 32
#define HMAC_KEY_SIZE 64
#define HMAC_B64_SIZE 45

#define DERIVED_KEY_LENGTH 32
#define PBKDF2_ITERATIONS 16384
#define SALT_APRSPOS "(9L73)_GHS^:(he#Ob6~C$eQ,yDdxZXx"
#define SALT_APRSMSG "#=^ouise@!_rQp,UL^{pUL.~!v[nnHSf"
#define SALT_SAPIKEY "*E^o2Zse@!_rQp:kL%{4qL.~!v[n&HS)"
#define SALT_APIKEY  "Qcb_N56Z9e@A1.8),&#++ekwR]?xc<y_"

/* 
 * Salts allows different keys to be derived for different purposes. They do not
 * have to be secret, but should have some entropy.
 */

static uint8_t _cryptkey[DERIVED_KEY_LENGTH]; 
static uint8_t _mcryptkey[DERIVED_KEY_LENGTH]; 
static uint8_t _apikey[DERIVED_KEY_LENGTH]; 
static uint8_t _sapikey[DERIVED_KEY_LENGTH]; 

#define TAG "secutils"



static char* restore_base64_padding(const char* input) {
    if (input == NULL) 
        return NULL;

    size_t len = strlen(input);
    if (input[len-1] == '=')
        return strdup(input);
    
    size_t remainder = len % 4;

    /* A valid unpadded Base64 string cannot have a remainder of 1.
     * (1 byte = 2 chars, 2 bytes = 3 chars, 3 bytes = 4 chars) 
     */
    if (remainder == 1) 
        return NULL; 
    
    /* Calculate how many '=' characters are needed (0, 1, or 2) */
    size_t padding = (remainder == 0) ? 0 : (4 - remainder);
    size_t total_len = len + padding;

    char* padded = (char*)malloc(total_len + 1);
    if (padded == NULL) 
        return NULL; 
    
    memcpy(padded, input, len);
    for (size_t i = 0; i < padding; i++) 
        padded[len + i] = '=';
    
    padded[total_len] = '\0';
    return padded;
}


/**
 * Derive a cryptographic key from a password and salt using PBKDF2
 * 
 * @param buf    Buffer to write the derived key to (must be at least 32 bytes and non-NULL)
 * @param passwd Password string (null-terminated)
 * @param salt   Salt string (null-terminated)
 * @return       Pointer to buf containing the derived key, or NULL on error
 */
uint8_t * sec_derive_key(uint8_t* buf, const char* passwd, const char* salt)
{
    /* Derive 256-bit AES key from password using PBKDF2 with HMAC-SHA256 */
    /* Validate input parameters */
    if (buf == NULL || passwd == NULL || salt == NULL) 
        return NULL;
    
    /* Derive the key using PBKDF2 */
    int ret = mbedtls_pkcs5_pbkdf2_hmac_ext(MBEDTLS_MD_SHA256,
            (const unsigned char *)passwd, strlen(passwd),
            (const unsigned char *)salt, strlen(salt),
            PBKDF2_ITERATIONS,
            DERIVED_KEY_LENGTH,
            buf);
    
    if (ret != 0) 
        return NULL;
    return buf;
}




/**
 * Encrypt a text using a key, and a nonce. 
 */
static uint8_t * gcm_siv_encrypt(uint8_t *buf, uint8_t* key, char* cleartext, size_t size, char* nonce) 
{
    uint8_t ivect[12], aad[1]; 
    memset(ivect, 0, 12);
    size_t nlen = strlen(nonce);
    if (nlen > 12)
        nlen = 12;
    strncpy((char*) ivect, nonce, nlen);
    GCM_SIV_encrypt ( 
            key, ivect,
            (void*) aad, 0,                 
            (void*) cleartext, size,  
            buf );    
    return buf;
}



/**
 * Decrypt a text using a key, and a nonce. 
 */
static bool gcm_siv_decrypt(uint8_t *buf, uint8_t* key, char* ciphertext, size_t size, char* nonce) 
{
    uint8_t ivect[12], aad[1]; 
    memset(ivect, 0, 12);
    size_t nlen = strlen(nonce);
    if (nlen > 12)
        nlen = 12;
    strncpy((char*) ivect, nonce, nlen);
    char res = GCM_SIV_decrypt ( 
            key, ivect,
            (void*) aad, 0,                 
            (void*) ciphertext, size,  
            (void*) buf );    
    return res;
}






/**
 * Set keys to be used for encryption. 
 * The keys are derived from a passphrase using PBKDF2. 
 */ 
void sec_set_cryptkey(char* keyphrase) {
    sec_derive_key(_cryptkey, keyphrase, SALT_APRSPOS);
    sec_derive_key(_mcryptkey, keyphrase, SALT_APRSMSG);
}


/**
 * Set a key to be used for API authentication. 
 * The key is derived from a passphrase using PBKDF2. 
 */ 
void sec_set_apikey(char* keyphrase) {
    sec_derive_key(_apikey, keyphrase, SALT_APIKEY);
}


/**
 * Set a key to be used for server API authentication. 
 * The key is derived from a passphrase using PBKDF2. 
 */ 
void sec_set_sapikey(char* keyphrase) {
    sec_derive_key(_sapikey, keyphrase, SALT_SAPIKEY);
}



/**
 *  Encrypt a string using AES-GCM-SIV.
 */
uint8_t * sec_encrypt(uint8_t *buf, char* cleartext, size_t size, char* nonce) {
    return gcm_siv_encrypt(buf, _cryptkey, cleartext, size, nonce);
}



/**
 *  Encrypt a string using AES-GCM-SIV. Encode with Base91
 */
size_t sec_encryptB91(char *res, size_t dsize, char* cleartext, size_t size, char* nonce) {
    size_t csize = size + 16;
    uint8_t *buf = (uint8_t*) malloc(csize);
    gcm_siv_encrypt(buf, _cryptkey, cleartext, size, nonce);
    size_t len = encodeBase91(buf, res, csize);
    free(buf);
    return len;
}



/**
 *  Encrypt a string using AES-GCM-SIV. Encode with Base64.
 */
size_t sec_encryptB64(char *res, size_t dsize, char* cleartext, size_t size, char* nonce, bool msg) {
    size_t csize = size + 16;
    size_t olen;
    uint8_t *buf = (uint8_t*) malloc(csize);
    gcm_siv_encrypt(buf, (msg ? _mcryptkey : _cryptkey), cleartext, size, nonce);
    
    mbedtls_base64_encode((unsigned char*) res, dsize, &olen, buf, csize);
    free(buf);
    return olen;
}



/**
 *  Decrypt a string using AES-GCM-SIV. The ciphertext is encoded with Base64.
 */
char sec_decryptB64(char *res, char* ciphertext, size_t size, char* nonce, bool msg) {
    uint8_t *cbuf = (uint8_t*) malloc(size+3);
    size_t olen;
    char* padded = restore_base64_padding(ciphertext);
    mbedtls_base64_decode((unsigned char*) cbuf, size+2, &olen, (unsigned char*) padded, strlen(padded));
    char retv = gcm_siv_decrypt((unsigned char*) res, (msg ? _mcryptkey :_cryptkey), (char*) cbuf, olen-16, nonce);
    free(padded);
    free(cbuf);
    res[olen-16] = '\0';
    return retv;
}


/*******************************************************************************************
 * Generate sha256 hash
 *******************************************************************************************/

char* sec_sha256_b64(char* res, uint8_t *data, int len) 
{
    uint8_t hash[SHA256_SIZE];
    
    mbedtls_sha256_context ss;
    mbedtls_sha256_init (&ss);
    mbedtls_sha256_starts (&ss, 0);
    if (len > 0)
        mbedtls_sha256_update (&ss, (uint8_t*) data, len);
    mbedtls_sha256_finish (&ss, hash);
    
    size_t olen;
    mbedtls_base64_encode((unsigned char*) res, SHA256_B64_SIZE+1, &olen, hash, SHA256_SIZE);
    return res;
}




/********************************************************************************************
 * HMAC based on SHA256 
 * data contains (some representation of) the content. It should not be repeated in a 
 * predictable way. It may be a good idea to include a nonce or timestamp.
 * The hash is converted to a base64 format and returned in the res buffer.
 * 
 * HMAC(H, K) == H(K ^ opad, H(K ^ ipad, text))
 * Implementation adapted from Adrian Perez
 * https://github.com/aperezdc/hmac-sha256/blob/master/hmac-sha256.c
 ********************************************************************************************/


#define I_PAD 0x36
#define O_PAD 0x5C


/* Use a key derived from the API.KEY passphrase */
char* sec_hmac_api(char* res, int hlen, uint8_t* data1, int len1, uint8_t* data2, int len2) 
{
    return sec_hmac(_apikey, DERIVED_KEY_LENGTH, res, hlen, data1, len1, data2, len2);
}


/* Use a key derived from the API.KEY passphrase */
char* sec_hmac_sapi(char* res, int hlen, uint8_t* data1, int len1, uint8_t* data2, int len2) 
{
    return sec_hmac(_sapikey, DERIVED_KEY_LENGTH, res, hlen, data1, len1, data2, len2);
}


/* Use any key that is provided */
char* sec_hmac(const uint8_t* k, int keylen, char* res, int hlen, uint8_t* data1, int len1, uint8_t* data2, int len2)
{      
    char b64hash[HMAC_B64_SIZE+1];
    uint8_t hash[HMAC_SHA256_SIZE];
    const uint8_t * key;
    
    /* IF key length is more than HMAC_KEY_SIZE, use a hash of it instead */
    if (keylen > HMAC_KEY_SIZE) {
        mbedtls_sha256((unsigned char*) k, keylen, hash, 0);
        keylen = HMAC_SHA256_SIZE;
        key = hash;
    }
    else
        key = k;
    
    /* Consider if this and the padding can be done once and stored. */
    
   /*
     * (1) append zeros to the end of K to create a HMAC_KEY_SIZE byte string
     * (2) XOR (bitwise exclusive-OR) the string computed in step
     *     (1) with ipad
     */
    uint8_t kx[HMAC_KEY_SIZE];
    for (size_t i = 0; i < keylen; i++) kx[i] = I_PAD ^ key[i];
    for (size_t i = keylen; i < HMAC_KEY_SIZE; i++) kx[i] = I_PAD ^ 0;


    /*
     * (3) append the stream of data 'text' to the string resulting
     *     from step (2)
     * (4) apply H to the stream generated in step (3)
     */  
    mbedtls_sha256_context ss;
    mbedtls_sha256_init (&ss);
    mbedtls_sha256_starts (&ss, 0);
    mbedtls_sha256_update (&ss, kx, HMAC_KEY_SIZE);
    if (len1 > 0)
        mbedtls_sha256_update (&ss, (uint8_t*) data1, len1);
    if (len2 > 0)
        mbedtls_sha256_update (&ss, (uint8_t*) data2, len2);
    
    mbedtls_sha256_finish (&ss, hash);
    
    /*
     * (5) XOR (bitwise exclusive-OR) the 64 byte string computed in
     *     step (1) with opad
     */
    for (size_t i = 0; i < keylen; i++) kx[i] = O_PAD ^ key[i];
    for (size_t i = keylen; i < HMAC_KEY_SIZE; i++) kx[i] = O_PAD ^ 0;
    
    /*
     * (6) append the H result from step (4) to the 64 byte string
     *     resulting from step (5)
     * (7) apply H to the stream generated in step (6)
     */
    mbedtls_sha256_init (&ss);
    mbedtls_sha256_starts (&ss, 0);
    mbedtls_sha256_update (&ss, kx, HMAC_KEY_SIZE);
    mbedtls_sha256_update (&ss, hash, HMAC_SHA256_SIZE);
    mbedtls_sha256_finish (&ss, hash);

    size_t olen;
    mbedtls_base64_encode((unsigned char*) b64hash, HMAC_B64_SIZE, &olen, hash, HMAC_SHA256_SIZE  );
    if (hlen >= 0) 
        b64hash[hlen] = 0;
    strcpy(res, b64hash);
    return res;
}


bool sec_isEncrypted() {
    return GET_BOOL_PARAM("CRYPTO.on", DFL_CRYPTO_ON);
}



void sec_init() {
    char k[129];
    get_str_param("CRYPTO.KEY", k, 128, DFL_CRYPTO_KEY);
    sec_set_cryptkey(k);
    get_str_param("API.KEY", k, 128, DFL_API_KEY);
    sec_set_apikey(k);
    get_str_param("TRKLOG.KEY", k, 128, DFL_TRKLOG_KEY);
    sec_set_sapikey(k);
}







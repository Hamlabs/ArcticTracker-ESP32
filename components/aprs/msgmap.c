#include <stdlib.h>
#include <string.h>
#include "defines.h"
#include "msgmap.h"



/* Simple linked list implementation */
msg_rec_t* msglist = NULL;




static msg_rec_t * msgmap_find(char* msgid, msg_rec_t** prev) {
    msg_rec_t* ptr = *prev = msglist;
    while (ptr != NULL) {
        if (strcmp(msgid, ptr->msgid) == 0)
            return ptr;
        *prev = ptr;
        ptr = ptr->next;
    }
    return NULL;
}



msg_rec_t * msgmap_get(char* msgid) {
    msg_rec_t* prev;
    return msgmap_find(msgid, &prev);
}



void msgmap_put(char* msgid, char* content) {
    msg_rec_t* ptr = malloc(sizeof(msg_rec_t));
    strcpy(ptr->msgid, msgid);
    ptr->content = strdup(content);
    ptr->next = msglist;
    msglist = ptr;
}




void msgmap_remove(char* msgid) {
    msg_rec_t* prev;
    msg_rec_t* ptr = msgmap_find(msgid, &prev);
    if (ptr==msglist)
        msglist = ptr->next;
    else
        prev->next = ptr->next;
        ;
    free(ptr->content);
    free(ptr);
}




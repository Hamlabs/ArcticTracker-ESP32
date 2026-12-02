

typedef struct _msg_rec_t {
    char msgid[8];
    char * content;
    struct _msg_rec_t *next;
} msg_rec_t;


msg_rec_t * msgmap_get(char* x_msgid); 
void msgmap_put(char* msgid, char* content);
void msgmap_remove(char* msgid);



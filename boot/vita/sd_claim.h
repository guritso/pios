#pragma once
#include "vendor/fatfs/ff.h"
/* Manual offline/SD updates only; the live signed pkg path is independent.
 * Never pick one of two requests; never overwrite an earlier claimed image. */
static inline FRESULT sd_inbox_stat(const char *path,int *exists)
{
    FILINFO info;
    FRESULT fr=f_stat(path,&info);
    if(fr==FR_NO_FILE||fr==FR_NO_PATH){*exists=0;return FR_OK;}
    if(fr!=FR_OK)return fr;
    if(info.fattrib&AM_DIR)return FR_INVALID_OBJECT;
    *exists=1;return FR_OK;
}
static inline FRESULT sd_claim_once(const char **claimed)
{
    static const char *const inbox[]={"1:/boot/update.ab","1:/update.ab"};
    static const char *const done[]={"1:/boot/update.run","1:/update.run"};
    int a,b;
    FRESULT fr=sd_inbox_stat(inbox[0],&a);
    if(!fr)fr=sd_inbox_stat(inbox[1],&b);
    if(fr)return fr;
    if(!a&&!b)return FR_NO_FILE;
    if(a&&b)return FR_EXIST;
    unsigned i=a?0:1;
    for(unsigned n=0;n<2;n++){
        int exists;fr=sd_inbox_stat(done[n],&exists);
        if(fr||exists)return fr?fr:FR_EXIST;
    }
    fr=f_rename(inbox[i],done[i]); /* FatFs no-replace rename on same volume */
    if(!fr)*claimed=done[i];
    return fr;
}

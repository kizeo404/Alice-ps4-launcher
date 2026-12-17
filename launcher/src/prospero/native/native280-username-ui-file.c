/* SPDX-License-Identifier: LGPL-2.1-or-later */
#include "native280-username-ui.h"
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int error(PwBlurNameFile *f,int value){f->last_error=value?value:EIO;return -1;}
static int directory(PwBlurNameFile *f,int create)
{
    struct stat st;
    if(lstat(f->directory,&st)) {
        if(errno!=ENOENT)return error(f,errno);
        if(!create)return PW_BLUR_NAME_FILE_MISSING;
        if(mkdir(f->directory,0700) && errno!=EEXIST)return error(f,errno);
        if(lstat(f->directory,&st))return error(f,errno);
    }
    if(!S_ISDIR(st.st_mode))return error(f,ENOTDIR);
    return PW_BLUR_NAME_FILE_OK;
}
/* Distinguish actual ENOENT from access/IO/type errors. Refuse symlinks/FIFOs,
 * and bound reads to65 bytes. Existing bytes remain untouched on every failure.
 */
static int raw(PwBlurNameFile *f,unsigned char bytes[PW_BLUR_NAME_DISK_MAX],size_t *size)
{
    struct stat before,after;int fd,flags=O_RDONLY|O_NONBLOCK;size_t got=0;
    if(lstat(f->path,&before))return errno==ENOENT?PW_BLUR_NAME_FILE_MISSING:error(f,errno);
    if(!S_ISREG(before.st_mode) || before.st_size<0 || before.st_size>PW_BLUR_NAME_DISK_MAX)return error(f,EINVAL);
#ifdef O_NOFOLLOW
    flags|=O_NOFOLLOW;
#endif
    fd=open(f->path,flags);
    if(fd<0)return error(f,errno);
    if(fstat(fd,&after) || !S_ISREG(after.st_mode) || before.st_dev!=after.st_dev || before.st_ino!=after.st_ino ||
       after.st_size!=before.st_size){int saved=errno;close(fd);return error(f,saved?saved:EAGAIN);}
    while(got<(size_t)before.st_size) {
        ssize_t n=read(fd,bytes+got,(size_t)before.st_size-got);
        if(n<0 && errno==EINTR)continue;
        if(n<=0){int saved=errno;close(fd);return error(f,saved?saved:EIO);}
        got+=(size_t)n;
    }
    unsigned char extra;ssize_t n;
    do n=read(fd,&extra,1);while(n<0 && errno==EINTR);
    int rc=close(fd);
    if(n!=0 || rc)return error(f,errno?errno:EAGAIN);
    *size=got;return PW_BLUR_NAME_FILE_OK;
}
int pw_blur_name_file_init(PwBlurNameFile *f,const char *root,int32_t user)
{
    if(!f || !root || root[0]!='/' || user<0)return -1;
    size_t length=strnlen(root,PW_BLUR_NAME_PATH);
    if(!length || length>=PW_BLUR_NAME_PATH)return -1;
    while(length>1 && root[length-1]=='/')--length;
    memset(f,0,sizeof(*f));f->user=user;
    int rc=snprintf(f->directory,sizeof(f->directory),"%.*s/player-names",(int)length,root);
    if(rc<0 || (size_t)rc>=sizeof(f->directory))return -1;
    rc=snprintf(f->path,sizeof(f->path),"%s/%08x.txt",f->directory,(unsigned)user);
    return rc>=0 && (size_t)rc<sizeof(f->path)?0:-1;
}
int pw_blur_name_file_load(void *context,int32_t user,char *text,size_t capacity)
{
    PwBlurNameFile *f=context;PwBlurName parsed;size_t size=0;
    if(!f || user!=f->user || !text || !capacity)return -1;
    text[0]=0;f->loaded=0;
    int rc=directory(f,0);
    if(rc<0)return rc;
    if(rc==PW_BLUR_NAME_FILE_MISSING){f->loaded=1;f->before_exists=0;f->before_size=0;return rc;}
    rc=raw(f,f->before,&size);
    if(rc<0)return rc;
    f->loaded=1;f->before_exists=rc==PW_BLUR_NAME_FILE_OK;f->before_size=size;
    if(rc==PW_BLUR_NAME_FILE_MISSING)return rc;
    if(!pw_blur_name_fallback_decode(f->before,size,&parsed) || !pw_blur_name_portable(&parsed))return PW_BLUR_NAME_FILE_INVALID;
    if(parsed.bytes+1>capacity)return error(f,ENOBUFS);
    memcpy(text,parsed.utf8,parsed.bytes+1);return PW_BLUR_NAME_FILE_OK;
}
int pw_blur_name_file_save(void *context,int32_t user,const char *text)
{
    PwBlurNameFile *f=context;PwBlurName parsed;char temp[PW_BLUR_NAME_PATH+48],next[PW_BLUR_NAME_UTF8_CAP];
    unsigned char current[PW_BLUR_NAME_DISK_MAX];size_t size=0,length=0;int fd=-1,created=0;
    if(!f || !f->loaded || user!=f->user || !pw_blur_name_validate(text,PW_BLUR_NAME_UTF8_CAP,&parsed) ||
       !pw_blur_name_portable(&parsed) || !pw_blur_name_fallback_encode(&parsed,next,sizeof(next),&length))return -1;
    if(directory(f,1))return -1;
    for(unsigned attempt=0;attempt<5;++attempt) {
        int count=snprintf(temp,sizeof(temp),"%s.tmp-%lu-%u",f->path,(unsigned long)getpid(),++f->serial);
        if(count<0 || (size_t)count>=sizeof(temp))return error(f,ENAMETOOLONG);
        fd=open(temp,O_WRONLY|O_CREAT|O_EXCL,0600);
        if(fd>=0){created=1;break;}
        if(errno!=EEXIST)return error(f,errno);
    }
    if(!created)return error(f,EEXIST);
    while(size<length) {
        ssize_t n=write(fd,next+size,length-size);
        if(n<0 && errno==EINTR)continue;
        if(n<=0)goto failed;
        size+=(size_t)n;
    }
    if(fsync(fd))goto failed;
    if(close(fd)){fd=-1;goto failed;}fd=-1;
    size=0;int rc=raw(f,current,&size);
    if(rc<0 || (f->before_exists?(rc!=PW_BLUR_NAME_FILE_OK || size!=f->before_size || memcmp(current,f->before,size)):
                                            rc!=PW_BLUR_NAME_FILE_MISSING)) {
        errno=EAGAIN;goto failed;
    }
    if(rename(temp,f->path))goto failed;
    created=0; /* Never unlink/restore a published or intervening destination. */
    int flags=O_RDONLY;
#ifdef O_DIRECTORY
    flags|=O_DIRECTORY;
#endif
    fd=open(f->directory,flags);
    if(fd<0 || fsync(fd))goto failed;
    if(close(fd)){fd=-1;goto failed;}fd=-1;
    size=0;rc=raw(f,current,&size);
    if(rc!=PW_BLUR_NAME_FILE_OK || size!=length || memcmp(current,next,length)){errno=EIO;goto failed;}
    memcpy(f->before,next,length);f->before_size=length;f->before_exists=1;f->last_error=0;return 0;
failed:
    {int saved=errno?errno:EIO;if(fd>=0)close(fd);if(created)unlink(temp);return error(f,saved);}
}

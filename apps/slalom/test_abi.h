#pragma once
/* Host-only exercise of the exact same game, atlas reader and rasterizer. */
#include <assert.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
enum { FB_WIDTH=160, FB_HEIGHT=128, SEEK_SET_=SEEK_SET, SEEK_END_=SEEK_END };
static const char *pkg_path;
static int sys_open(const char *s,int flags)
{
    return !strcmp(s,"/bin/slalom") ? open(pkg_path,flags):-1;
}
static int sys_read(int fd,void *p,unsigned n){return (int)read(fd,p,n);}
static int sys_lseek(int fd,int offset,int whence){return (int)lseek(fd,offset,whence);}

/* SPDX-License-Identifier: LGPL-2.1-or-later */
#include "native279-username.h"
#include <string.h>

static void clear(PwBlurName *out) { memset(out,0,sizeof(*out)); out->user_id=-1; }

int pw_blur_name_validate(const char *text, size_t extent, PwBlurName *out)
{
    PwBlurName value;
    size_t length=0, i=0, units=0, scalars=0;
    int visible=0;
    if(!out) return 0;
    clear(out); clear(&value);
    if(!text || !extent) return 0;
    while(length<extent && length<PW_BLUR_NAME_UTF8_CAP && text[length]) ++length;
    if(!length || length>=extent || length>=PW_BLUR_NAME_UTF8_CAP) return 0;
    while(i<length) {
        unsigned char first=(unsigned char)text[i++];
        uint32_t code; unsigned extra; uint32_t minimum;
        if(first<0x80) {code=first;extra=0;minimum=0;}
        else if(first>=0xc2 && first<=0xdf) {code=first&31;extra=1;minimum=0x80;}
        else if(first>=0xe0 && first<=0xef) {code=first&15;extra=2;minimum=0x800;}
        else if(first>=0xf0 && first<=0xf4) {code=first&7;extra=3;minimum=0x10000;}
        else return 0;
        if(i+extra>length) return 0;
        for(unsigned j=0;j<extra;++j) {
            unsigned char next=(unsigned char)text[i++];
            if((next&0xc0)!=0x80) return 0;
            code=(code<<6)|(next&63);
        }
        if(code<minimum || code>0x10ffff || (code>=0xd800 && code<=0xdfff) ||
           code<0x20 || (code>=0x7f && code<=0x9f) || code==0x2028 || code==0x2029 ||
           (code&0xffff)==0xfffe || (code&0xffff)==0xffff || ++scalars>PW_BLUR_NAME_SCALARS) return 0;
        if(!(code==0x20 || code==0xa0 || code==0x1680 || (code>=0x2000 && code<=0x200a) ||
             code==0x202f || code==0x205f || code==0x3000)) visible=1;
        if(units+(code<0x10000?1u:2u)>=PW_BLUR_NAME_UTF16_CAP) return 0;
        if(code<0x10000) value.utf16[units++]=(uint16_t)code;
        else {code-=0x10000;value.utf16[units++]=(uint16_t)(0xd800+(code>>10));
              value.utf16[units++]=(uint16_t)(0xdc00+(code&1023));}
    }
    if(!visible) return 0;
    memcpy(value.utf8,text,length+1);
    value.bytes=length;value.units=units;value.scalars=scalars;*out=value;
    return 1;
}

int pw_blur_name_select(const PwBlurNameOps *ops,const char *fallback,size_t extent,PwBlurName *out)
{
    char text[PW_BLUR_NAME_UTF8_CAP];
    PwBlurName selected;
    int32_t user=-1,foreground_rc=-1,username_rc=-1;
    if(!out) return PW_BLUR_NAME_NEEDS_ENTRY;
    clear(out);
    if(ops && ops->foreground && ops->username) {
        foreground_rc=ops->foreground(&user);
        if(foreground_rc!=0) user=-1;
        if(foreground_rc==0 && user>=0) {
            /* Do not force a terminator: a service that omitted it must fail,
             * rather than silently accepting a truncated name. */
            memset(text,0xa5,sizeof(text));
            username_rc=ops->username(user,text,sizeof(text));
            if(username_rc==0 && pw_blur_name_validate(text,sizeof(text),&selected)) {
                selected.source=PW_BLUR_NAME_LOCAL;goto done;
            }
        }
    }
    if(pw_blur_name_validate(fallback,extent,&selected)) selected.source=PW_BLUR_NAME_FALLBACK;
    else clear(&selected);
done:
    selected.user_id=user;selected.foreground_rc=foreground_rc;selected.username_rc=username_rc;
    *out=selected;return out->source;
}

int pw_blur_name_fallback_decode(const void *bytes,size_t size,PwBlurName *out)
{
    char line[PW_BLUR_NAME_UTF8_CAP];
    if(!out) return 0;
    clear(out);
    if(!bytes || !size || size>PW_BLUR_NAME_UTF8_CAP) return 0;
    const char *input=bytes;
    if(input[size-1]=='\n') --size;
    if(!size || size>=sizeof(line) || memchr(input,0,size)) return 0;
    memcpy(line,input,size);line[size]=0;
    if(!pw_blur_name_validate(line,size+1,out)) return 0;
    out->source=PW_BLUR_NAME_FALLBACK;
    return 1;
}

int pw_blur_name_fallback_encode(const PwBlurName *name,char *out,size_t cap,size_t *size)
{
    PwBlurName checked;
    if(size) *size=0;
    if(!name || !out || !size || !pw_blur_name_validate(name->utf8,sizeof(name->utf8),&checked) ||
       cap<checked.bytes+1) return 0;
    memcpy(out,checked.utf8,checked.bytes);out[checked.bytes]='\n';*size=checked.bytes+1;
    return 1;
}

#define _POSIX_C_SOURCE 200809L
#include <elf.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

struct buffer { unsigned char *data; size_t size, capacity; };

static int append(struct buffer *b, const void *data, size_t n)
{
    if (b->size + n > b->capacity) {
        size_t cap = b->capacity ? b->capacity : 128;
        while (cap < b->size + n) cap *= 2;
        void *p = realloc(b->data, cap);
        if (!p) return -1;
        b->data = p; b->capacity = cap;
    }
    memcpy(b->data + b->size, data, n);
    b->size += n;
    return 0;
}

static char *trim(char *s)
{
    while (*s == ' ' || *s == '\t') ++s;
    size_t n = strlen(s);
    while (n && (s[n-1] == ' ' || s[n-1] == '\t' || s[n-1] == '\r' || s[n-1] == '\n')) s[--n] = 0;
    return s;
}

static char *strip_comment(char *line)
{
    char quote=0;
    int escaped=0;
    for(char *p=line; *p; ++p) {
        if (escaped) {
            escaped=0;
            continue;
        }
        if (*p=='\\' && quote) {
            escaped=1;
            continue;
        }
        if (quote) {
            if (*p==quote) quote=0;
        } else if (*p=='"' || *p=='\'') {
            quote=*p;
        } else if (*p==';') {
            *p=0;
            break;
        }
    }
    return line;
}

static int emit_instruction(struct buffer *b, char *line, int is64)
{
    static const unsigned char nop[] = {0x90}, ret[] = {0xc3}, syscall[] = {0x0f,0x05};
    static const unsigned char int80[] = {0xcd,0x80};
    static const unsigned char xor_eax[] = {0x31,0xc0};
    static const unsigned char xor_ebx[] = {0x31,0xdb};
    static const unsigned char xor_edi[] = {0x31,0xff};
    if (!strcmp(line,"nop")) return append(b,nop,sizeof(nop));
    if (!strcmp(line,"ret")) return append(b,ret,sizeof(ret));
    if (!strcmp(line,"syscall") && is64) return append(b,syscall,sizeof(syscall));
    if (!strcmp(line,"int 0x80") || !strcmp(line,"int $0x80")) return append(b,int80,sizeof(int80));
    if (!strcmp(line,"xor eax, eax")) return append(b,xor_eax,sizeof(xor_eax));
    if (!strcmp(line,"xor ebx, ebx")) return append(b,xor_ebx,sizeof(xor_ebx));
    if (!strcmp(line,"xor edi, edi") && is64) return append(b,xor_edi,sizeof(xor_edi));
    const char *regs[] = {"mov eax,","mov ebx,","mov edi,","mov rax,","mov rdi,"};
    const unsigned char opcodes[] = {0xb8,0xbb,0xbf,0xc7,0xc7};
    const unsigned char modrm[] = {0,0,0,0xc0,0xc7};
    for (size_t r=0;r<5;r++) {
        size_t n=strlen(regs[r]);
        if ((r==2 || r==3 || r==4) && !is64) continue;
        if (!strncmp(line,regs[r],n)) {
            char *value_text=trim(line+n);
            char *end;
            long long value=strtoll(value_text,&end,0);
            if (end==value_text || *trim(end) || errno==ERANGE) return -1;

            if (r>=3) {
                if (value<INT32_MIN || value>INT32_MAX) return -1;
                unsigned char code[7]={
                    0x48,opcodes[r],modrm[r],
                    (unsigned char)value,
                    (unsigned char)((uint32_t)value>>8),
                    (unsigned char)((uint32_t)value>>16),
                    (unsigned char)((uint32_t)value>>24)
                };
                return append(b,code,sizeof(code));
            }

            if (value<0 || (unsigned long long)value>UINT32_MAX) return -1;
            uint32_t immediate=(uint32_t)value;
            unsigned char code[5]={
                opcodes[r],
                (unsigned char)immediate,
                (unsigned char)(immediate>>8),
                (unsigned char)(immediate>>16),
                (unsigned char)(immediate>>24)
            };
            return append(b,code,sizeof(code));
        }
    }
    if (!strncmp(line,".byte",5) && (line[5]==' ' || line[5]=='\t')) {
        char *p=line+5;
        while (*p) {
            p=trim(p);
            if (!*p) break;
            char *end;
            unsigned long v=strtoul(p,&end,0);
            if (end==p || v>255) return -1;
            unsigned char byte=(unsigned char)v;
            if (append(b,&byte,1)) return -1;
            p=trim(end);
            if (*p==',') ++p;
            else if (*p) return -1;
        }
        return 0;
    }
    if (!strncmp(line,".ascii",6) && (line[6]==' ' || line[6]=='\t')) {
        char *p=trim(line+6);
        if (!*p) return -1;
        while (*p) {
            char quote=*p++;
            if (quote!='"' && quote!='\'') return -1;
            int closed=0;
            while (*p) {
                if (*p==quote) {
                    ++p;
                    closed=1;
                    break;
                }
                unsigned char byte;
                if (*p!='\\') {
                    byte=(unsigned char)*p++;
                } else {
                    ++p;
                    if (!*p) return -1;
                    switch (*p) {
                        case 'a': byte='\a'; ++p; break;
                        case 'b': byte='\b'; ++p; break;
                        case 'f': byte='\f'; ++p; break;
                        case 'n': byte='\n'; ++p; break;
                        case 'r': byte='\r'; ++p; break;
                        case 't': byte='\t'; ++p; break;
                        case 'v': byte='\v'; ++p; break;
                        case '\\': byte='\\'; ++p; break;
                        case '"': byte='"'; ++p; break;
                        case '\'': byte='\''; ++p; break;
                        case 'x': {
                            ++p;
                            unsigned value=0;
                            int digits=0;
                            while (*p && digits<2) {
                                char c=*p;
                                unsigned digit;
                                if (c >= '0' && c <= '9') digit=(unsigned)(c-'0');
                                else if (c >= 'a' && c <= 'f') digit=(unsigned)(c-'a'+10);
                                else if (c >= 'A' && c <= 'F') digit=(unsigned)(c-'A'+10);
                                else break;
                                value=value*16+digit;
                                ++p;
                                ++digits;
                            }
                            if (!digits) return -1;
                            byte=(unsigned char)value;
                            break;
                        }
                        default:
                            if (*p >= '0' && *p <= '7') {
                                unsigned value=0;
                                int digits=0;
                                while (*p >= '0' && *p <= '7' && digits<3) {
                                    value=value*8+(unsigned)(*p-'0');
                                    ++p;
                                    ++digits;
                                }
                                byte=(unsigned char)value;
                            } else {
                                byte=(unsigned char)*p++;
                            }
                            break;
                    }
                }
                if (append(b,&byte,1)) return -1;
            }
            if (!closed) return -1;
            p=trim(p);
            if (!*p) break;
            if (*p!=',') return -1;
            p=trim(p+1);
            if (!*p) return -1;
        }
        return 0;
    }
    return -1;
}

static int write_object(const char *path, struct buffer *text, int is64)
{
    static const char names[]="\0.text\0.shstrtab\0";
    FILE *f=fopen(path,"wb"); if(!f) return -1;
    int ok=0;
    if(is64) {
        Elf64_Ehdr h={0}; Elf64_Shdr s[3]={{0}};
        h.e_ident[EI_MAG0]=ELFMAG0; h.e_ident[EI_MAG1]=ELFMAG1; h.e_ident[EI_MAG2]=ELFMAG2; h.e_ident[EI_MAG3]=ELFMAG3;
        h.e_ident[EI_CLASS]=ELFCLASS64; h.e_ident[EI_DATA]=ELFDATA2LSB; h.e_ident[EI_VERSION]=EV_CURRENT;
        h.e_type=ET_REL; h.e_machine=EM_X86_64; h.e_version=EV_CURRENT; h.e_ehsize=sizeof(h);
        h.e_shoff=(sizeof(h)+text->size+7U)&~(uint64_t)7U; h.e_shentsize=sizeof(Elf64_Shdr); h.e_shnum=3; h.e_shstrndx=2;
        s[1].sh_name=1; s[1].sh_type=SHT_PROGBITS; s[1].sh_flags=SHF_ALLOC|SHF_EXECINSTR; s[1].sh_offset=sizeof(h); s[1].sh_size=text->size; s[1].sh_addralign=16;
        s[2].sh_name=7; s[2].sh_type=SHT_STRTAB; s[2].sh_offset=h.e_shoff+sizeof(Elf64_Shdr)*3; s[2].sh_size=sizeof(names); s[2].sh_addralign=1;
        ok=fwrite(&h,sizeof(h),1,f)==1 && fwrite(text->data,text->size,1,f)==1;
        if(ok) { unsigned char pad[8]={0}; size_t used=sizeof(h)+text->size; ok=fwrite(pad,1,(size_t)h.e_shoff-used,f)==(size_t)h.e_shoff-used; }
        if(ok) ok=fwrite(s,sizeof(s),1,f)==1 && fwrite(names,sizeof(names),1,f)==1;
    } else {
        Elf32_Ehdr h={0}; Elf32_Shdr s[3]={{0}};
        h.e_ident[EI_MAG0]=ELFMAG0; h.e_ident[EI_MAG1]=ELFMAG1; h.e_ident[EI_MAG2]=ELFMAG2; h.e_ident[EI_MAG3]=ELFMAG3;
        h.e_ident[EI_CLASS]=ELFCLASS32; h.e_ident[EI_DATA]=ELFDATA2LSB; h.e_ident[EI_VERSION]=EV_CURRENT;
        h.e_type=ET_REL; h.e_machine=EM_386; h.e_version=EV_CURRENT; h.e_ehsize=sizeof(h);
        h.e_shoff=(sizeof(h)+text->size+3U)&~(uint32_t)3U; h.e_shentsize=sizeof(Elf32_Shdr); h.e_shnum=3; h.e_shstrndx=2;
        s[1].sh_name=1; s[1].sh_type=SHT_PROGBITS; s[1].sh_flags=SHF_ALLOC|SHF_EXECINSTR; s[1].sh_offset=sizeof(h); s[1].sh_size=text->size; s[1].sh_addralign=16;
        s[2].sh_name=7; s[2].sh_type=SHT_STRTAB; s[2].sh_offset=h.e_shoff+sizeof(Elf32_Shdr)*3; s[2].sh_size=sizeof(names); s[2].sh_addralign=1;
        ok=fwrite(&h,sizeof(h),1,f)==1 && fwrite(text->data,text->size,1,f)==1;
        if(ok) { unsigned char pad[4]={0}; size_t used=sizeof(h)+text->size; ok=fwrite(pad,1,(size_t)h.e_shoff-used,f)==(size_t)h.e_shoff-used; }
        if(ok) ok=fwrite(s,sizeof(s),1,f)==1 && fwrite(names,sizeof(names),1,f)==1;
    }
    if(fclose(f)) ok=0;
    return ok?chmod(path,0644):-1;
}

int main(int argc,char **argv)
{
    const char *input=NULL,*output=NULL,*target="x86_64";
    for(int i=1;i<argc;i++) {
        if(!strcmp(argv[i],"-o") && i+1<argc) output=argv[++i];
        else if(!strcmp(argv[i],"-m32")) target="i386";
        else if(!strcmp(argv[i],"-m64")) target="x86_64";
        else if(!strcmp(argv[i],"--target") && i+1<argc) target=argv[++i];
        else if(!strcmp(argv[i],"--help")) { puts("mcc-as [-m32|-m64] -o output.o input.s"); return 0; }
        else if(argv[i][0]=='-') { fprintf(stderr,"mcc-as: unknown option: %s\n",argv[i]); return 2; }
        else input=argv[i];
    }
    if(!input||!output|| (strcmp(target,"i386")&&strcmp(target,"x86_64"))) { fprintf(stderr,"usage: mcc-as [-m32|-m64] -o output.o input.s\n"); return 2; }
    FILE *f=fopen(input,"r"); if(!f){perror(input);return 1;}
    struct buffer text={0}; char *line=NULL; size_t cap=0; ssize_t len; unsigned lineno=0; int failed=0;
    while((len=getline(&line,&cap,f))!=-1) {
        (void)len; ++lineno;
        char *p=trim(line);
        p=strip_comment(p);
        p=trim(p); if(!*p)continue;
        if(p[strlen(p)-1]==':' || !strncmp(p,".global ",8) || !strncmp(p,".globl ",7) || !strcmp(p,".text") || !strcmp(p,".section .text") || !strcmp(p,".intel_syntax noprefix")) continue;
        if(emit_instruction(&text,p,!strcmp(target,"x86_64"))) { fprintf(stderr,"%s:%u: mcc-as: unsupported or invalid instruction: %s\n",input,lineno,p); failed=1; break; }
    }
    free(line); fclose(f);
    if(!failed && !text.size) { fprintf(stderr,"mcc-as: input contains no instructions\n"); failed=1; }
    if(!failed && write_object(output,&text,!strcmp(target,"x86_64"))) { perror(output); failed=1; }
    free(text.data);
    return failed?1:0;
}

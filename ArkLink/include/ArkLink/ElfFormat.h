#ifndef ARKLINK_ELFFORMAT_H
#define ARKLINK_ELFFORMAT_H
#include <stdint.h>
/* ELF64 is an output format, independent of the linker's host OS. */
typedef struct {
    uint8_t e_ident[16];uint16_t e_type,e_machine;uint32_t e_version;
    uint64_t e_entry,e_phoff,e_shoff;uint32_t e_flags;
    uint16_t e_ehsize,e_phentsize,e_phnum,e_shentsize,e_shnum,e_shstrndx;
} Elf64_Ehdr;
typedef struct {
    uint32_t p_type,p_flags;uint64_t p_offset,p_vaddr,p_paddr,p_filesz,p_memsz,p_align;
} Elf64_Phdr;
typedef struct {
    uint32_t sh_name,sh_type;uint64_t sh_flags,sh_addr,sh_offset,sh_size;
    uint32_t sh_link,sh_info;uint64_t sh_addralign,sh_entsize;
} Elf64_Shdr;
typedef struct {
    uint32_t st_name;uint8_t st_info,st_other;uint16_t st_shndx;uint64_t st_value,st_size;
} Elf64_Sym;
typedef struct {uint64_t r_offset,r_info;int64_t r_addend;} Elf64_Rela;
typedef struct {int64_t d_tag;union {uint64_t d_val,d_ptr;} d_un;} Elf64_Dyn;
_Static_assert(sizeof(Elf64_Ehdr)==64,"ELF64 header layout");
_Static_assert(sizeof(Elf64_Phdr)==56,"ELF64 program header layout");
_Static_assert(sizeof(Elf64_Shdr)==64,"ELF64 section header layout");
_Static_assert(sizeof(Elf64_Sym)==24,"ELF64 symbol layout");
_Static_assert(sizeof(Elf64_Rela)==24,"ELF64 relocation layout");
_Static_assert(sizeof(Elf64_Dyn)==16,"ELF64 dynamic tag layout");
#define ELFMAG "\177ELF"
#define SELFMAG 4
#define EI_CLASS 4
#define EI_DATA 5
#define EI_VERSION 6
#define ELFCLASS64 2
#define ELFDATA2LSB 1
#define EV_CURRENT 1
#define ET_EXEC 2
#define ET_DYN 3
#define EM_X86_64 62
#define PT_LOAD 1
#define PT_DYNAMIC 2
#define PT_INTERP 3
#define PT_GNU_STACK 0x6474e551u
#define PT_GNU_RELRO 0x6474e552u
#define PF_X 1
#define PF_W 2
#define PF_R 4
#define SHT_PROGBITS 1
#define SHT_STRTAB 3
#define SHT_RELA 4
#define SHT_HASH 5
#define SHT_DYNAMIC 6
#define SHT_NOBITS 8
#define SHT_DYNSYM 11
#define SHF_WRITE 1
#define SHF_ALLOC 2
#define SHF_EXECINSTR 4
#define STB_GLOBAL 1
#define STT_OBJECT 1
#define STT_FUNC 2
#define STT_COMMON 5
#define ELF64_ST_INFO(binding,type) (((binding)<<4)|((type)&15))
#define ELF64_R_INFO(symbol,type) (((uint64_t)(symbol)<<32)|(uint32_t)(type))
#define R_X86_64_64 1
#define R_X86_64_GLOB_DAT 6
#define R_X86_64_RELATIVE 8
#define DT_NULL 0
#define DT_NEEDED 1
#define DT_HASH 4
#define DT_STRTAB 5
#define DT_SYMTAB 6
#define DT_RELA 7
#define DT_RELASZ 8
#define DT_RELAENT 9
#define DT_STRSZ 10
#define DT_SYMENT 11
#define DT_TEXTREL 22
#define DT_BIND_NOW 24
#define DT_FLAGS 30
#define DF_TEXTREL 4
#define DF_BIND_NOW 8
#endif

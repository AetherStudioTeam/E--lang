#ifndef ARKLINK_DEBUG_H
#define ARKLINK_DEBUG_H
#include "Backend.h"
#include "Loader.h"
/* Consume bounded native debug manifests after final section addresses exist.
 * ELF debug sections are non-allocated and never change a runtime address. */
ArkLinkResult ark_debug_append_elf(ArkLinkUnit* const* units, size_t count, ArkBackendOutput* output);
ArkLinkResult ark_debug_append_pe(ArkLinkUnit* const* units, size_t count, ArkBackendOutput* output);
ArkLinkResult ark_pe_append_unwind(ArkLinkUnit* const* units, size_t count, ArkBackendOutput* output);
ArkLinkResult ark_pe_coalesce_sections(const ArkBackendInput* input, ArkBackendOutput* output);
#endif

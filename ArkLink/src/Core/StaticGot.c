#include "ArkLink/StaticGot.h"
#include "ArkLink/Backend.h"
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

ArkLinkResult ark_resolver_static_got(ArkResolverPlan* plan) {
    if (!plan || !plan->backend_input) {
        return ARK_LINK_ERR_INVALID_ARGUMENT;
    }
    ArkBackendInput* input = plan->backend_input;
    if (input->output_type != ARK_OUTPUT_EXECUTABLE || input->import_count) {
        return ARK_LINK_OK;
    }
    if (plan->reloc_count > 0 && !plan->relocs) {
        return ARK_LINK_ERR_INVALID_ARGUMENT;
    }
    if (input->section_count > 0 && !input->sections) {
        return ARK_LINK_ERR_INVALID_ARGUMENT;
    }
    size_t references = 0;
    for (size_t i = 0; i < plan->reloc_count; ++i) {
        if (plan->relocs[i].type == ARK_RELOC_GOTPC32) {
            ++references;
        }
    }
    if (!references) {
        return ARK_LINK_OK;
    }
    for (size_t i = 0; i < plan->reloc_count; ++i) {
        const ArkResolverReloc* relocation = &plan->relocs[i];
        if (!relocation->symbol || !plan->symbols || relocation->symbol < plan->symbols ||
            relocation->symbol >= plan->symbols + plan->symbol_count) {
            return ARK_LINK_ERR_FORMAT;
        }
        if (relocation->section_index >= input->section_count) {
            return ARK_LINK_ERR_FORMAT;
        }
        if (relocation->type == ARK_RELOC_GOTPC32 && !relocation->symbol->defined) {
            return ARK_LINK_ERR_FORMAT;
        }
    }
    if (plan->symbol_count > SIZE_MAX / sizeof(size_t) || input->section_count >= UINT32_MAX) {
        return ARK_LINK_ERR_FORMAT;
    }
    size_t* slots = malloc(plan->symbol_count * sizeof(*slots));
    if (!slots) {
        return ARK_LINK_ERR_MEMORY;
    }
    for (size_t i = 0; i < plan->symbol_count; ++i) {
        slots[i] = SIZE_MAX;
    }
    size_t count = 0;
    ArkLinkResult status = ARK_LINK_ERR_FORMAT;
    for (size_t i = 0; i < plan->reloc_count; ++i) {
        ArkResolverReloc* relocation = &plan->relocs[i];
        if (relocation->type != ARK_RELOC_GOTPC32) {
            continue;
        }
        const ArkResolverSymbol* symbol = relocation->symbol;
        if (!symbol || !symbol->defined || symbol < plan->symbols || symbol >= plan->symbols + plan->symbol_count) {
            goto failed;
        }
        size_t index = (size_t)(symbol - plan->symbols);
        if (slots[index] == SIZE_MAX) {
            slots[index] = count++;
        }
    }
    if (count > UINT32_MAX / 8 || count > SIZE_MAX - plan->symbol_count ||
        plan->symbol_count + count > SIZE_MAX / sizeof(ArkResolverSymbol) || count > SIZE_MAX - plan->reloc_count ||
        plan->reloc_count + count > SIZE_MAX / sizeof(ArkResolverReloc) ||
        input->section_count + 1 > SIZE_MAX / sizeof(ArkSectionBuffer)) {
        goto failed;
    }
    status = ARK_LINK_ERR_MEMORY;
    ArkResolverSymbol* symbols = calloc(plan->symbol_count + count, sizeof(*symbols));
    ArkResolverReloc* relocs = calloc(plan->reloc_count + count, sizeof(*relocs));
    ArkSectionBuffer* sections = calloc(input->section_count + 1, sizeof(*sections));
    uint8_t* bytes = calloc(count, 8);
    if (!symbols || !relocs || !sections || !bytes) {
        free(symbols);
        free(relocs);
        free(sections);
        free(bytes);
        goto failed;
    }
    memcpy(symbols, plan->symbols, plan->symbol_count * sizeof(*symbols));
    memcpy(sections, input->sections, input->section_count * sizeof(*sections));
    uint32_t section_index = (uint32_t)input->section_count;
    sections[section_index].data = bytes;
    sections[section_index].size = sections[section_index].capacity = count * 8;
    sections[section_index].alignment = 8;
    sections[section_index].kind = ARK_SECTION_RODATA;
    sections[section_index].flags = ARK_SECTION_READ;
    for (size_t i = 0; i < plan->symbol_count; ++i) {
        if (slots[i] == SIZE_MAX) {
            continue;
        }
        size_t slot = slots[i];
        ArkResolverSymbol* cell = &symbols[plan->symbol_count + slot];
        char name[64];
        snprintf(name, sizeof(name), ".@arklink-got.%zu", slot);
        cell->name = strdup(name);
        if (!cell->name) {
            for (size_t j = plan->symbol_count; j < plan->symbol_count + count; ++j) {
                free((void*)symbols[j].name);
            }
            free(symbols);
            free(relocs);
            free(sections);
            free(bytes);
            goto failed;
        }
        cell->name_owned = 1;
        cell->binding = ARK_BIND_LOCAL;
        cell->type = ARK_SYM_OBJECT;
        cell->defined = 1;
        cell->section_index = section_index;
        cell->value = (uint32_t)(slot * 8);
        cell->size = 8;
        ArkResolverReloc* pointer = &relocs[plan->reloc_count + slot];
        pointer->type = ARK_RELOC_ABS64;
        pointer->symbol = &symbols[i];
        pointer->section = &sections[section_index];
        pointer->section_index = section_index;
        pointer->offset = (uint32_t)(slot * 8);
    }
    for (size_t i = 0; i < plan->reloc_count; ++i) {
        relocs[i] = plan->relocs[i];
        size_t symbol_index = (size_t)(relocs[i].symbol - plan->symbols);
        relocs[i].section = &sections[relocs[i].section_index];
        relocs[i].symbol = &symbols[symbol_index];
        if (relocs[i].type == ARK_RELOC_GOTPC32) {
            relocs[i].type = ARK_RELOC_PC32;
            relocs[i].symbol = &symbols[plan->symbol_count + slots[symbol_index]];
        }
    }
    /* Publish all arrays together so allocation failure preserves the plan. */
    free(plan->symbols);
    free(plan->relocs);
    free(input->sections);
    plan->symbols = symbols;
    plan->symbol_count += count;
    plan->relocs = relocs;
    plan->reloc_count += count;
    input->sections = sections;
    input->section_count += 1;
    input->relocs = relocs;
    input->reloc_count = plan->reloc_count;
    free(slots);
    return ARK_LINK_OK;
failed:
    free(slots);
    return status;
}

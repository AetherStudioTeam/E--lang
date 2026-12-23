#ifndef ARKLINK_COMMON_SYMBOLS_H
#define ARKLINK_COMMON_SYMBOLS_H

#include "Resolver.h"

#ifdef __cplusplus
extern "C" {
#endif

/* A tentative definition is not an undefined reference or a weak definition.
 * Merge it before ordinary strong/weak resolution. Return 1 when handled, 0
 * when neither symbol is common, and -1 for an invalid common descriptor. */
int ark_common_merge(ArkResolverSymbol* selected, const ArkResolverSymbol* candidate);

/* Allocate selected common definitions once in a zero-fill section after all
 * ordinary sections. The section remains empty when no common survived. */
ArkLinkResult ark_common_layout(ArkResolverSymbol* symbols, size_t count, uint32_t section_index,
                                ArkSectionBuffer* section);

#ifdef __cplusplus
}
#endif
#endif

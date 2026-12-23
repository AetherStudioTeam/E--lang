#ifndef ARKLINK_NATIVE_ABI_H
#define ARKLINK_NATIVE_ABI_H

#include "Context.h"
#include "Loader.h"

/* Exact native contracts are checked before symbol resolution or output. */
/** @brief Validate native ABI manifests and contracts across units, recording diagnostics on ctx. */
ArkLinkResult ark_native_abi_validate(ArkLinkContext* ctx, ArkLinkUnit* const* units, size_t count);

#endif

#ifndef ARKLINK_FOREIGN_IMPORTS_H
#define ARKLINK_FOREIGN_IMPORTS_H

#include "Context.h"
#include "Loader.h"

/** @brief Attach library import authority from the FFI manifest in unit to its symbols. */
ArkLinkResult ark_foreign_imports_attach(ArkLinkContext* ctx, ArkLinkUnit* unit);

#endif

#ifndef ARKLINK_STATIC_GOT_H
#define ARKLINK_STATIC_GOT_H
#include "Resolver.h"

/* Give resolved PIC references real pointer cells in a static ELF image. */
ArkLinkResult ark_resolver_static_got(ArkResolverPlan* plan);

#endif

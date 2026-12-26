// Back to registers in the Ctx, for the few functions that break the calling convention.
#undef CR
#undef LR
#undef CTR
#undef CA
#define CR(n) c->cr[n]
#define LR c->lr
#define CTR c->ctr
#define CA c->ca

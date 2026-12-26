// For functions whose registers are C locals (see src/abi.rs): flags too.
#undef CR
#undef LR
#undef CTR
#undef CA
#define CR(n) cr[n]
#define LR lr_
#define CTR ctr_
#define CA ca_
#define STATE u8 cr[8] = {0}; u32 lr_ = 0, ctr_ = 0, ca_ = 0; (void)cr; (void)lr_; (void)ctr_; (void)ca_

#ifndef XH_RULE_CACHE_H
#define XH_RULE_CACHE_H

/* Release reconstructible rule data while preserving registered paths and
 * package/program configuration. Call only at a synchronous phase boundary
 * when no borrowed rule/template/object/target references remain alive.
 * This does not change individual core API lifetimes or provide thread safety. */
void xh_rule_caches_release(void);

#endif

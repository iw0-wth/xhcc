/* Explicit synchronous tool boundaries may reclaim these reloadable tables. */
#include "xh_rule_cache.h"
#include "xh_semantic.h"
#include "xh_abi.h"
#include "xh_typeclass.h"
#include "xh_rules.h"
#include "xh_object_rules.h"
#include "xh_target_rules.h"
#include "xh_relocation.h"
#include "xh_template.h"

void xh_rule_caches_release(void) {
    xh_semantic_release();
    xh_abi_release();
    xh_typeclass_release();
    xh_encoding_release();
    xh_sequence_release();
    xh_object_rules_release();
    xh_target_rules_release();
    xh_relocation_release();
    xh_template_release();
}

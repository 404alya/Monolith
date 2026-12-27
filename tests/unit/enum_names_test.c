// Unit check of the runtime's enum-to-name functions: every MS_QualityLevel has a name of its own
// (no NULL, no two alike) and MS_QualityFromName reads each one back as its level; unknown names are
// refused. Out-of-range values are a caller's bug (an assert), so they aren't called here. Runs under
// ASan + UBSan through ./build.sh test enum_names.
#include "monolith_scene.h"
#include <stdio.h>
#include <string.h>

static int fails;

// Prints one result line; counts the failures
static void Expect(const char *what, bool ok)
{
    printf("%s %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok) fails++;
}

int main(void)
{
    // The quality levels: a name each, distinct, and the round trip name -> level
    for (int i = MS_QUALITY_POTATO; i <= MS_QUALITY_CUSTOM; i++) {
        const char *name = MS_QualityName((MS_QualityLevel)i);
        char what[96];
        snprintf(what, sizeof(what), "quality level %d has a name (%s)", i, name ? name : "NULL");
        Expect(what, name && name[0]);
        if (!name) continue;
        for (int j = MS_QUALITY_POTATO; j < i; j++) {
            const char *other = MS_QualityName((MS_QualityLevel)j);
            snprintf(what, sizeof(what), "quality levels %d and %d have different names", j, i);
            Expect(what, other && strcmp(other, name) != 0);
        }
        MS_QualityLevel back = (MS_QualityLevel)-1;
        snprintf(what, sizeof(what), "\"%s\" reads back as level %d", name, i);
        Expect(what, MS_QualityFromName(name, &back) && back == (MS_QualityLevel)i);
    }

    // The words settings files, --quality and bench reports use stay the same
    static const char *const WORDS[] = { "potato", "low", "medium", "high", "ultra", "custom" };
    for (int i = 0; i < (int)(sizeof(WORDS) / sizeof(WORDS[0])); i++) {
        const char *name = MS_QualityName((MS_QualityLevel)i);
        char what[96];
        snprintf(what, sizeof(what), "quality level %d is still called \"%s\"", i, WORDS[i]);
        Expect(what, name && strcmp(name, WORDS[i]) == 0);
    }

    MS_QualityLevel untouched = MS_QUALITY_HIGH;
    Expect("an unknown name is refused and leaves the level alone",
           !MS_QualityFromName("invalid", &untouched) && untouched == MS_QUALITY_HIGH);
    Expect("names are case-sensitive", !MS_QualityFromName("Ultra", &untouched));

    printf(fails ? "enum_names: %d FAILED\n" : "enum_names: OK\n", fails);
    MS_ClearError();
    return fails ? 1 : 0;
}

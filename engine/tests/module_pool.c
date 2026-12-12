/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the NXAevora contributors */
/* The loader's worker pool (nx/loader/module_pool.c) with jobs > 1: more jobs than units, 0 jobs, an abort the pool
   ignores, two failures, and a NULL label. No LLVM call and no game data: a fake compile and label. */
#include "nx/loader/module_pool.h"
#include "common/utilities/common.h"
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { UNITS_MAX = 8 };

typedef struct {
    int fails[UNITS_MAX];
    const char* reason[UNITS_MAX];
    int calls[UNITS_MAX];
    int labeled[UNITS_MAX];
} Fixture;

static int failures;

static void check(int condition, const char* what) {
    if (!condition) {
        fprintf(stderr, "FAIL: %s\n", what);
        ++failures;
    }
}

static int fake_compile(void* context, size_t index, char* error, size_t error_size) {
    Fixture* fixture = (Fixture*)context;
    ++fixture->calls[index];
    if (fixture->fails[index]) {
        snprintf(error, error_size, "%s", fixture->reason[index]);
        return 1;
    }
    return 0;
}

static char* fake_label(void* context, size_t index) {
    Fixture* fixture = (Fixture*)context;
    char* label = (char*)malloc(32);
    if (label) snprintf(label, 32, "unit %zu", index);
    fixture->labeled[index] = 1;
    return label;
}

static void fixture_init(Fixture* fixture, SnxModuleUnit* units, size_t count) {
    memset(fixture, 0, sizeof(*fixture));
    memset(units, 0, count * sizeof(*units));
}

static int run_pool(Fixture* fixture, SnxModuleUnit* units, size_t count, unsigned jobs, int abortable,
                    char* (*label)(void*, size_t), char* error, size_t error_size) {
    SnxUnitPool pool;
    memset(&pool, 0, sizeof(pool));
    pool.units = units;
    pool.count = count;
    pool.jobs = jobs;
    pool.abortable = abortable;
    pool.context = fixture;
    pool.compile = fake_compile;
    pool.label = label;
    error[0] = 0;
    return snx_unit_pool_run(&pool, error, error_size);
}

int main(void) {
    /* more jobs than units: jobs is clamped to the unit count (module_pool.c:118), every unit compiles once */
    {
        Fixture fixture;
        SnxModuleUnit units[UNITS_MAX];
        char error[1024];
        size_t i;
        fixture_init(&fixture, units, 3);
        check(run_pool(&fixture, units, 3, 8, 0, fake_label, error, sizeof error) == 0, "8 jobs, 3 units: result 0");
        for (i = 0; i < 3; ++i) check(fixture.calls[i] == 1, "8 jobs, 3 units: every unit once");
        for (i = 0; i < 3; ++i) check(fixture.labeled[i] == 1, "8 jobs, 3 units: every unit labeled");
    }
    /* 0 jobs: jobs is clamped to 1 (module_pool.c:119), the pool still runs every unit */
    {
        Fixture fixture;
        SnxModuleUnit units[UNITS_MAX];
        char error[1024];
        size_t i;
        fixture_init(&fixture, units, 4);
        check(run_pool(&fixture, units, 4, 0, 0, fake_label, error, sizeof error) == 0, "0 jobs: result 0");
        for (i = 0; i < 4; ++i) check(fixture.calls[i] == 1, "0 jobs: every unit once");
    }
    /* abortable = 0: the pool does not read the abort request (module_pool.c:60), so it runs every unit even when
       the request is set (snx_abort_request, common.c:1381) */
    {
        Fixture fixture;
        SnxModuleUnit units[UNITS_MAX];
        char error[1024];
        size_t i;
        fixture_init(&fixture, units, 5);
        snx_abort_request(1);
        check(run_pool(&fixture, units, 5, 4, 0, fake_label, error, sizeof error) == 0, "abortable 0: result 0");
        snx_abort_request(0);
        for (i = 0; i < 5; ++i) check(fixture.calls[i] == 1, "abortable 0: every unit once");
    }
    /* two units fail, jobs > 1: the error is a failing unit's reason, and after the first failure no new unit starts
       (module_pool.c:60-90). Units after the failing one may have run before the failure was seen, so no thread order
       is assumed: the pool guarantees that every unit before the failing one was claimed, and a claimed unit
       completes. */
    {
        Fixture fixture;
        SnxModuleUnit units[UNITS_MAX];
        char error[1024];
        size_t i, ran = 0, first = 0;
        int rc;
        fixture_init(&fixture, units, 6);
        fixture.fails[2] = 1;
        fixture.reason[2] = "unit 2 failed";
        fixture.fails[4] = 1;
        fixture.reason[4] = "unit 4 failed";
        rc = run_pool(&fixture, units, 6, 3, 0, fake_label, error, sizeof error);
        check(rc != 0, "two failures: result not 0");
        if (strcmp(error, "unit 2 failed") == 0) first = 2;
        else if (strcmp(error, "unit 4 failed") == 0) first = 4;
        check(first != 0, "two failures: a failing unit's reason");
        for (i = 0; i < 6; ++i) {
            check(fixture.calls[i] <= 1, "two failures: every unit at most once");
            if (fixture.calls[i]) ++ran;
        }
        for (i = 0; i <= first; ++i) check(fixture.calls[i] == 1, "two failures: every unit to the first failure ran");
        check(ran >= first + 1 && ran <= 6, "two failures: the run count follows the rule");
    }
    /* label == NULL: the pool runs every unit and calls no label, so it reports no line (module_pool.c:75,82) */
    {
        Fixture fixture;
        SnxModuleUnit units[UNITS_MAX];
        char error[1024];
        size_t i;
        fixture_init(&fixture, units, 3);
        check(run_pool(&fixture, units, 3, 4, 0, NULL, error, sizeof error) == 0, "NULL label: result 0");
        for (i = 0; i < 3; ++i) check(fixture.calls[i] == 1, "NULL label: every unit once");
        for (i = 0; i < 3; ++i) check(fixture.labeled[i] == 0, "NULL label: no label");
    }

    if (failures) {
        fprintf(stderr, "%d failure(s)\n", failures);
        return 1;
    }
    puts("module_pool: ok");
    return 0;
}

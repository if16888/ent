#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ent_script.h"

#if defined(ENT_EXPECT_LUA)
#if !defined(ENT_ENABLE_LUA) || ENT_ENABLE_LUA != ENT_EXPECT_LUA
#error Unexpected Lua backend configuration
#endif
#endif

static int iExpect(bool condition, const char* message)
{
    if(!condition)
    {
        fprintf(stderr, "%s\n", message);
        return 1;
    }
    return 0;
}

#if defined(ENT_SCRIPT_INIT_TEST_HOOKS)
static bool sFailOpen;
static unsigned int sDenied;
static unsigned int sOpenedAtDenial;
static unsigned int sReset;
static size_t sRemaining;

bool iENT_ScriptTestFailOpenAllocation(unsigned int opened)
{
    if(sFailOpen)
    {
        if(sDenied == 0)
        {
            sOpenedAtDenial = opened;
        }
        ++sDenied;
        return true;
    }
    return false;
}

void iENT_ScriptTestReset(size_t remaining)
{
    ++sReset;
    sRemaining = remaining;
}

static int iExpectInitFailure(const char* root)
{
    ENT_SCRIPT_RET_T out;

    sFailOpen = true;
    sDenied = 0;
    sOpenedAtDenial = 0;
    sReset = 0;
    sRemaining = (size_t)-1;
    if(iExpect(ENT_ScriptInit(root) == ENT_SCR_LOAD_FAILED,
               "library initialization failure must return LOAD_FAILED") ||
       iExpect(sDenied > 0 && sOpenedAtDenial == 1,
               "inject allocation failure after the first library was registered") ||
       iExpect(sReset == 1 && sRemaining == 0,
               "partial Lua state must release all tracked allocations") ||
       iExpect(ENT_ScriptReload("order.lua") == ENT_SCR_NOT_INITIALIZED,
               "failed initialization must leave an uninitialized context") ||
       iExpect(ENT_ScriptCall("order_total", NULL, &out) == ENT_SCR_NOT_INITIALIZED,
               "failed initialization must not allow calls") ||
       iExpect(ENT_ScriptClose() == ENT_SCR_NOT_INITIALIZED,
               "failed initialization must not publish a state"))
    {
        return 1;
    }
    sFailOpen = false;
    return 0;
}
#endif

int main(int argc, char** argv)
{
    const char* root;
    unsigned int i;
    ENT_SCRIPT_RET_T out;
#if ENT_ENABLE_LUA
    ENT_SCRIPT_KV_T items[3] = {0};
    ENT_SCRIPT_ARG_T in;

    items[0].key = "quantity";
    items[0].type = ENT_SCRIPT_ARG_INT_E;
    items[0].intValue = 3;
    items[1].key = "price";
    items[1].type = ENT_SCRIPT_ARG_INT_E;
    items[1].intValue = 14;
    items[2].key = "label";
    items[2].value = "order";
    items[2].type = ENT_SCRIPT_ARG_STRING_E;
    in.items = items;
    in.count = 3;
#endif

    if(argc != 2)
    {
        fprintf(stderr, "usage: test_ent_script_lifecycle <fixture-directory>\n");
        return EXIT_FAILURE;
    }
    root = argv[1];

    for(i = 0; i < 8; ++i)
    {
#if defined(ENT_SCRIPT_INIT_TEST_HOOKS)
        if(iExpectInitFailure(root))
        {
            return EXIT_FAILURE;
        }
#endif
        if(iExpect(ENT_ScriptInit(root) == ENT_SYS_NORMAL, "initialize script context") ||
           iExpect(ENT_ScriptInit(root) == ENT_SCR_ALREADY_INIT, "duplicate initialization"))
        {
            return EXIT_FAILURE;
        }
#if ENT_ENABLE_LUA
        if(iExpect(ENT_ScriptReload("init_error.lua") == ENT_SCR_RUNTIME_FAILED,
                   "ordinary rule initialization error must return RUNTIME_FAILED") ||
           iExpect(ENT_ScriptReload("order.lua") == ENT_SYS_NORMAL, "load valid rule after error") ||
           iExpect(ENT_ScriptCall("order_total", &in, &out) == ENT_SYS_NORMAL, "call valid rule") ||
           iExpect(out.code == 42 && strcmp(out.message, "ORDER") == 0, "business result"))
        {
            return EXIT_FAILURE;
        }
#else
        if(iExpect(ENT_ScriptReload("order.lua") == ENT_SCR_UNSUPPORTED, "Lua-disabled reload") ||
           iExpect(ENT_ScriptCall("order_total", NULL, &out) == ENT_SCR_UNSUPPORTED, "Lua-disabled call"))
        {
            return EXIT_FAILURE;
        }
#endif
        if(iExpect(ENT_ScriptClose() == ENT_SYS_NORMAL, "close script context") ||
           iExpect(ENT_ScriptClose() == ENT_SCR_NOT_INITIALIZED, "duplicate close"))
        {
            return EXIT_FAILURE;
        }
#if defined(ENT_SCRIPT_INIT_TEST_HOOKS)
        if(iExpect(sReset == 2 && sRemaining == 0, "successful close releases all tracked allocations"))
        {
            return EXIT_FAILURE;
        }
#endif
    }

    puts("script lifecycle OK");
    return EXIT_SUCCESS;
}

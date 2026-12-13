#include "ress_util.h"
#include <stdbool.h>

int RESS_FmtFixed(char *buf, size_t size, float value, uint8_t decimals)
{
    static const uint32_t p10[] = { 1U, 10U, 100U, 1000U, 10000U };

    if (decimals > 4U)
    {
        decimals = 4U;
    }

    if (value != value) /* NaN guard */
    {
        value = 0.0f;
    }

    bool neg = (value < 0.0f);
    double a = neg ? -(double)value : (double)value;
    if (a > 4.0e18)
    {
        a = 4.0e18; /* only infinity or absurd values get here */
    }

    /* The whole part is split at 10^9 into two 32-bit halves, so large values
     * such as energy totals stay intact and nano printf needs no %llu. */
    uint32_t high = (uint32_t)(a / 1.0e9);
    double rest = a - (double)high * 1.0e9;
    uint32_t low = (uint32_t)rest;
    uint32_t fp = (uint32_t)((rest - (double)low) * (double)p10[decimals] + 0.5);

    if (fp >= p10[decimals]) /* rounding carried into the whole part */
    {
        fp -= p10[decimals];
        if (++low >= 1000000000U)
        {
            low = 0U;
            high++;
        }
    }

    if (high == 0U && low == 0U && fp == 0U)
    {
        neg = false; /* avoid "-0.0" */
    }

    char whole[24];
    if (high != 0U)
    {
        snprintf(whole, sizeof(whole), "%lu%09lu", (unsigned long)high, (unsigned long)low);
    }
    else
    {
        snprintf(whole, sizeof(whole), "%lu", (unsigned long)low);
    }

    if (decimals == 0U)
    {
        return snprintf(buf, size, "%s%s", neg ? "-" : "", whole);
    }

    return snprintf(buf, size, "%s%s.%0*lu", neg ? "-" : "", whole,
                    (int)decimals, (unsigned long)fp);
}

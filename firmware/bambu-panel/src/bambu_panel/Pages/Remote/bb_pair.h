#pragma once
#include <stdint.h>
#ifdef PAIR_TEST
#define BAMBUDDY_URL_MAX 128
#define BAMBUDDY_KEY_MAX 96
#else
#include "bambuddy.h"
#endif
typedef struct { char url[BAMBUDDY_URL_MAX],key[BAMBUDDY_KEY_MAX]; } bb_pair_value;
int bb_pair_begin(int tf);
void bb_pair_stop(void);
int bb_pair_get(bb_pair_value *out);

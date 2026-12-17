#pragma once

#include "Page.h"

/* 远程打印：经 Bambuddy 查看、控制并下发打印（任何网络） */
extern const page_t page_remote;
/* Bambuddy 服务器地址与 API Key */
extern const page_t page_bambuddy;

/* One toast per finished Bambuddy command, whichever page is showing (1 s app tick). */
void remote_feedback_poll(void);
/* Confirmed stop through Bambuddy, shared by Home and the remote page. */
void remote_confirm_stop(void);

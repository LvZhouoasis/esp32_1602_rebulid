#pragma once

#include <cstdint>

/**
 * @file power_policy.h
 * @brief 运行时功耗策略（三级功耗模式状态机）。
 *
 * 三档：Performance（240MHz 满速）/ ConnectedBalanced（有连接省电）/ Standby（DFS 降频+light sleep）。
 * 组装根每帧调用 powerPolicyTick()，由它根据菜单/应用/推流状态切档，
 * 并联动 CPU 频率锁、WiFi 省电、发射功率、TCP 服务起停。
 */

void powerPolicyInit();

/** 每帧评估并应用功耗档位（含 TCP 服务起停）。在持有 WiFi 连接的上下文里调用。 */
void powerPolicyTick();

/** 当前档位下的 accept 轮询间隔（毫秒），供推流泵节流 */
uint32_t powerPolicyAcceptIntervalMs();

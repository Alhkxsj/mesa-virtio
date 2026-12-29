/*
 * Copyright © 2026 Alhkxsj
 * SPDX-License-Identifier: MIT
 */

#ifndef PANVK_KBASE_DVFS_H
#define PANVK_KBASE_DVFS_H

#include <stdbool.h>
#include <stdint.h>

struct panvk_kbase_dvfs_state;

typedef bool (*panvk_kbase_dvfs_busy_fn)(void *ctx);

#ifdef __linux__
void panvk_kbase_configure_dvfs(const char *device_path);
struct panvk_kbase_dvfs_state *panvk_kbase_dvfs_create(const char *device_path,
                                                       uint32_t prod_id);
void panvk_kbase_dvfs_register_queue(struct panvk_kbase_dvfs_state *state,
                                     void *queue_ctx,
                                     panvk_kbase_dvfs_busy_fn is_busy);
void panvk_kbase_dvfs_unregister_queue(struct panvk_kbase_dvfs_state *state,
                                       void *queue_ctx);
void panvk_kbase_dvfs_notify_active(struct panvk_kbase_dvfs_state *state);
void panvk_kbase_dvfs_notify_present(struct panvk_kbase_dvfs_state *state);
void panvk_kbase_dvfs_destroy(struct panvk_kbase_dvfs_state *state);
#else
static inline void panvk_kbase_configure_dvfs(const char *device_path) { (void)device_path; }
static inline struct panvk_kbase_dvfs_state *panvk_kbase_dvfs_create(const char *device_path, uint32_t prod_id) { (void)device_path; (void)prod_id; return NULL; }
static inline void panvk_kbase_dvfs_register_queue(struct panvk_kbase_dvfs_state *state, void *queue_ctx, panvk_kbase_dvfs_busy_fn is_busy) { (void)state; (void)queue_ctx; (void)is_busy; }
static inline void panvk_kbase_dvfs_unregister_queue(struct panvk_kbase_dvfs_state *state, void *queue_ctx) { (void)state; (void)queue_ctx; }
static inline void panvk_kbase_dvfs_notify_active(struct panvk_kbase_dvfs_state *state) { (void)state; }
static inline void panvk_kbase_dvfs_notify_present(struct panvk_kbase_dvfs_state *state) { (void)state; }
static inline void panvk_kbase_dvfs_destroy(struct panvk_kbase_dvfs_state *state) { (void)state; }
#endif

#endif

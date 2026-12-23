#pragma once
typedef struct { int count, max_count, init_count, wait_threads; unsigned attr, option; } ee_sema_t;
typedef struct { int status; void *func, *stack; int stack_size; void *gp_reg; int initial_priority, current_priority; unsigned attr, option; } ee_thread_t;
typedef struct { int status; void *func, *stack; int stack_size; void *gp_reg; int initial_priority, current_priority; unsigned attr, option; } ee_thread_status_t;
extern "C" { extern void *_gp; }
inline int CreateSema(ee_sema_t *) { return 1; } inline int DeleteSema(int) { return 0; } inline int SignalSema(int) { return 0; } inline int iSignalSema(int) { return 0; } inline int WaitSema(int) { return 0; }
inline int CreateThread(ee_thread_t *) { return 5; } inline int StartThread(int, void *) { return 0; } inline int TerminateThread(int) { return 0; } inline int DeleteThread(int) { return 0; } inline void ExitDeleteThread() {}
inline int ReferThreadStatus(int, ee_thread_status_t *) { return -1; } inline int ChangeThreadPriority(int, int) { return 0; }

#ifndef SIDMEISTER_THREADING_H
#define SIDMEISTER_THREADING_H

typedef void *(*sid_thread_entry)(void *);

struct sid_thread;
struct sid_mutex;
struct sid_condition;

int sid_thread_create(struct sid_thread **out_thread, sid_thread_entry entry, void *user_data);
void sid_thread_join(struct sid_thread *thread);
void sid_thread_destroy(struct sid_thread *thread);

int sid_mutex_create(struct sid_mutex **out_mutex);
void sid_mutex_destroy(struct sid_mutex *mutex);
void sid_mutex_lock(struct sid_mutex *mutex);
void sid_mutex_unlock(struct sid_mutex *mutex);

int sid_condition_create(struct sid_condition **out_cond);
void sid_condition_destroy(struct sid_condition *cond);
void sid_condition_wait(struct sid_condition *cond, struct sid_mutex *mutex);
void sid_condition_signal(struct sid_condition *cond);
void sid_condition_broadcast(struct sid_condition *cond);

#endif /* SIDMEISTER_THREADING_H */

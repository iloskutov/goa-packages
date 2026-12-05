/*
 * Copyright (c) 2026, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Platform.h>

#if defined(AK_OS_GENODE)

#    include <AK/HashMap.h>
#    include <pthread.h>
#    include <unistd.h>

namespace AK {

// On Genode, the processes of the browser are threads of one component. getpid() tells them apart (each thread has the
// ID of the process that started it), and what is a singleton of a process elsewhere is one of each of them here.
template<typename T>
T& process_local(T* (*create)())
{
    static thread_local T* s_cached = nullptr;
    if (s_cached)
        return *s_cached;

    static pthread_mutex_t s_mutex = PTHREAD_MUTEX_INITIALIZER;
    static HashMap<pid_t, T*>* s_instances = nullptr;

    pthread_mutex_lock(&s_mutex);
    if (!s_instances)
        s_instances = new HashMap<pid_t, T*>;
    auto pid = getpid();
    auto it = s_instances->find(pid);
    T* instance = it != s_instances->end() ? it->value : nullptr;
    if (!instance) {
        instance = create();
        s_instances->set(pid, instance);
    }
    pthread_mutex_unlock(&s_mutex);

    s_cached = instance;
    return *instance;
}

}

using AK::process_local;

#endif

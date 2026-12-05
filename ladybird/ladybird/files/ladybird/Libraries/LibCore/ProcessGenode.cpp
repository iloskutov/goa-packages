/*
 * Copyright (c) 2026, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/HashMap.h>
#include <AK/LexicalPath.h>
#include <AK/NeverDestroyed.h>
#include <AK/Vector.h>
#include <LibCore/Process.h>
#include <LibCore/ProcessGenode.h>
#include <LibCore/System.h>

#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

namespace Core {

namespace {

// Helpers parse JavaScript and lay out pages, so their threads get the largest stack Genode allows.
constexpr size_t helper_stack_size = 8 * MiB;

struct InProcessChild {
    pid_t pid { 0 };
    pid_t parent_pid { 0 };
    ByteString name;
    InProcessMain entry { nullptr };
    Vector<ByteString> arguments;
    Optional<Vector<ByteString>> environment;
    pthread_t thread {};
    int exit_code { 0 };
    bool exited { false };
    bool joined { false };
};

struct Locker {
    explicit Locker(pthread_mutex_t& mutex)
        : m_mutex(mutex)
    {
        pthread_mutex_lock(&m_mutex);
    }
    ~Locker() { pthread_mutex_unlock(&m_mutex); }
    pthread_mutex_t& m_mutex;
};

struct State {
    pthread_mutex_t mutex = PTHREAD_MUTEX_INITIALIZER;
    HashMap<ByteString, InProcessMain> executables;
    HashMap<pid_t, InProcessChild*> children;
    pid_t next_pid { 1000 };
};

State& state()
{
    static NeverDestroyed<State> s_state;
    return *s_state;
}

thread_local InProcessChild* s_current_child { nullptr };

void (*s_component_exit)(int) { nullptr };

void* run_child(void* argument)
{
    auto& child = *static_cast<InProcessChild*>(argument);
    s_current_child = &child;
    inproc_unix_set_thread_pid(child.pid);

    Vector<char*> argv;
    for (auto const& argument : child.arguments)
        argv.append(const_cast<char*>(argument.characters()));
    argv.append(nullptr);

    auto exit_code = child.entry(static_cast<int>(child.arguments.size()), argv.data());

    Locker locker(state().mutex);
    child.exit_code = exit_code;
    child.exited = true;
    return nullptr;
}

}

void register_in_process_executable(StringView name, InProcessMain entry)
{
    Locker locker(state().mutex);
    state().executables.set(name, entry);
}

Optional<StringView> in_process_environment_variable(StringView name)
{
    auto* child = s_current_child;
    if (!child || !child->environment.has_value())
        return {};
    for (auto const& entry : *child->environment) {
        auto view = entry.view();
        if (view.length() > name.length() && view.starts_with(name) && view[name.length()] == '=')
            return view.substring_view(name.length() + 1);
    }
    return {};
}

Process::Process(Process&& other)
    : m_pid(exchange(other.m_pid, 0))
{
}

Process& Process::operator=(Process&& other)
{
    m_pid = exchange(other.m_pid, 0);
    return *this;
}

Process::~Process()
{
}

ErrorOr<Process> Process::spawn(ProcessSpawnOptions const& options)
{
    auto name = LexicalPath::basename(options.executable);

    InProcessMain entry = nullptr;
    {
        Locker locker(state().mutex);
        auto it = state().executables.find(name);
        if (it == state().executables.end())
            return Error::from_errno(ENOENT);
        entry = it->value;
    }

    // The child shares the descriptors of the parent, which closes the ones it passed: those stay open for the child.
    for (auto const& action : options.file_actions) {
        if (auto const* dup = action.get_pointer<FileAction::DupFd>(); dup && dup->fd > STDERR_FILENO)
            inproc_unix_hold_fd(dup->fd);
    }

    auto* child = new InProcessChild;
    child->name = name;
    child->entry = entry;
    child->arguments.append(name);
    for (auto const& argument : options.arguments)
        child->arguments.append(argument);
    child->environment = options.environment;

    child->parent_pid = getpid();
    {
        Locker locker(state().mutex);
        child->pid = state().next_pid++;
        state().children.set(child->pid, child);
    }

    pthread_attr_t attributes;
    pthread_attr_init(&attributes);
    pthread_attr_setstacksize(&attributes, helper_stack_size);
    auto result = pthread_create(&child->thread, &attributes, run_child, child);
    pthread_attr_destroy(&attributes);
    if (result != 0) {
        Locker locker(state().mutex);
        state().children.remove(child->pid);
        delete child;
        return Error::from_errno(result);
    }

    auto thread_name = ByteString::formatted("{}", name);
    pthread_setname_np(child->thread, thread_name.characters());

    dbgln("Started {} in process (pid {})", name, child->pid);
    return Process { child->pid };
}

ErrorOr<Process> Process::spawn(StringView path, ReadonlySpan<ByteString> arguments)
{
    return spawn({ .executable = path, .arguments = arguments });
}

ErrorOr<Process> Process::spawn(StringView path, ReadonlySpan<StringView> arguments)
{
    Vector<ByteString> backing_strings;
    for (auto const& argument : arguments)
        backing_strings.append(argument);
    return spawn({ .executable = path, .arguments = backing_strings });
}

ErrorOr<String> Process::get_name()
{
    if (s_current_child)
        return String::from_byte_string(s_current_child->name);
    return "ladybird"_string;
}

void set_in_process_component_exit(void (*exit)(int status))
{
    s_component_exit = exit;
}

void Process::terminate_immediately(int status)
{
    // Like a process that ends, the thread of a helper leaves its objects to their fate. The libc's _exit() would destroy
    // the statics of all processes under the feet of the others.
    InProcessChild* child = nullptr;
    {
        Locker locker(state().mutex);
        child = state().children.get(getpid()).value_or(nullptr);
        if (child && state().children.contains(child->parent_pid)) {
            child->exit_code = status;
            child->exited = true;
        } else {
            child = nullptr;
        }
    }
    if (child)
        pthread_exit(nullptr);

    fflush(nullptr);
    if (s_component_exit)
        s_component_exit(status);
    _exit(status);
}

ErrorOr<void> Process::terminate_process(pid_t pid, TerminationMode)
{
    // A thread can't be killed. The helper ends once its connections are gone.
    Locker locker(state().mutex);
    if (!state().children.contains(pid))
        return Error::from_errno(ESRCH);
    return {};
}

void Process::wait_for_debugger_and_break()
{
}

ErrorOr<bool> Process::is_being_debugged()
{
    return false;
}

pid_t Process::pid() const
{
    return m_pid;
}

ErrorOr<int> Process::wait_for_termination() const
{
    InProcessChild* child = nullptr;
    {
        Locker locker(state().mutex);
        auto it = state().children.find(m_pid);
        if (it == state().children.end())
            return Error::from_errno(ECHILD);
        child = it->value;
    }

    pthread_join(child->thread, nullptr);

    Locker locker(state().mutex);
    auto exit_code = child->exit_code;
    state().children.remove(m_pid);
    delete child;
    return exit_code;
}

}

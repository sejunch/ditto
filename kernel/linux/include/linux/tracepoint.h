/* linux/tracepoint.h: tracepoints, as Linux without CONFIG_TRACEPOINTS: each event's trace_<name>() is an empty inline
 * SPDX-License-Identifier: MIT */
#ifndef _LKPI_LINUX_TRACEPOINT_H
#define _LKPI_LINUX_TRACEPOINT_H
#define PARAMS(args...) args
#define TP_PROTO(args...) args
#define TP_ARGS(args...) args
#define TP_CONDITION(args...) args
#define DECLARE_TRACE(name, proto, args) \
    static inline void trace_##name(proto) {} \
    static inline bool trace_##name##_enabled(void) { return false; }
#define DEFINE_TRACE(name, proto, args)
#define TRACE_EVENT(name, proto, args, tstruct, assign, print) DECLARE_TRACE(name, PARAMS(proto), PARAMS(args))
#define DECLARE_EVENT_CLASS(name, proto, args, tstruct, assign, print)
#define DEFINE_EVENT(template, name, proto, args) DECLARE_TRACE(name, PARAMS(proto), PARAMS(args))
#define TRACE_EVENT_CONDITION(name, proto, args, cond, tstruct, assign, print) DECLARE_TRACE(name, PARAMS(proto), PARAMS(args))
#endif

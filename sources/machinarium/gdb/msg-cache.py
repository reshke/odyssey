"""Inspect machinarium message caches and allocation counters in GDB.

Load from GDB with:
    source /path/to/odyssey/sources/machinarium/gdb/msg-cache.py

Commands:
    info msgcache                   summary for every machinarium machine
    info msgcache --details         print every cached message buffer
    info msgcache worker            show machines whose name contains 'worker'
    info msgcache --details worker  detailed output for worker machines
    info mmalloc                     MM_MEM_PROF counters by machine/coroutine
    info mmalloc worker              counters for worker machines only

For byte counters, Odyssey must be built with MM_MEM_PROF (make
build_relmemprof). The counters cover mm_malloc/mm_realloc allocations and
are attributed to the currently running coroutine, not to allocation sites.
For heap profiles with allocation call stacks, use a build with
USE_TCMALLOC_PROFILE=ON and set HEAPPROFILE when starting Odyssey; those
profiles are written separately from GDB.
"""

import gdb


def field_offset(type_, name):
    for field in type_.fields():
        if field.name == name:
            return field.bitpos // 8
    raise gdb.GdbError(f"field {name!r} not found in {type_}")


def read_string(pointer):
    if int(pointer) == 0:
        return "<unnamed>"
    try:
        return pointer.cast(gdb.lookup_type("char").pointer()).string()
    except gdb.error:
        return "<unreadable>"


def iterate_list(head, element_type, link_field, limit=1000000):
    """Yield objects embedded in an mm_list_t ring."""
    list_pointer_type = gdb.lookup_type("struct mm_list").pointer()
    element_pointer_type = element_type.pointer()
    link_offset = field_offset(element_type, link_field)
    head_address = int(head)
    link_address = int(head.dereference()["next"])
    visited = 0

    while link_address != head_address:
        visited += 1
        if visited > limit:
            raise gdb.GdbError("list appears to be corrupt")

        element_address = link_address - link_offset
        element = gdb.Value(element_address).cast(
            element_pointer_type
        ).dereference()
        yield element
        link_address = int(
            gdb.Value(link_address)
            .cast(list_pointer_type)
            .dereference()["next"]
        )


class MessageCacheCommand(gdb.Command):
    """Show per-machine cached message count and buffer capacity."""

    def __init__(self):
        super().__init__("info msgcache", gdb.COMMAND_STATUS)

    def invoke(self, args, from_tty):
        argv = gdb.string_to_argv(args)
        details = "--details" in argv
        filters = [arg for arg in argv if arg != "--details"]
        if len(filters) > 1:
            raise gdb.GdbError(
                "usage: info msgcache [--details] [machine-name-substring]"
            )
        name_filter = filters[0] if filters else None

        try:
            manager = gdb.parse_and_eval("machinarium.machine_mgr")
        except gdb.error as error:
            raise gdb.GdbError(
                "can't read machinarium.machine_mgr; load the matching "
                "Odyssey binary and debug symbols"
            ) from error

        machine_type = gdb.lookup_type("struct mm_machine")
        message_type = gdb.lookup_type("struct mm_msg")

        machine_head = manager["list"].address

        total_count = 0
        total_size = 0
        total_allocated = 0
        total_gc = 0
        shown = 0

        gdb.write(
            "id   machine              cached  cache_bytes  allocated  freed\n"
        )

        for machine in iterate_list(
            machine_head, machine_type, "link", 100000
        ):
            name = read_string(machine["name"])
            if name_filter and name_filter not in name:
                continue

            cache = machine["msg_cache"]
            count = int(cache["count"])
            size = int(cache["size"])
            allocated = int(cache["count_allocated"])
            gc = int(cache["count_gc"])
            machine_id = int(machine["id"])

            gdb.write(
                f"{machine_id:<4} {name[:20]:<20} {count:>6} "
                f"{size:>12} {allocated:>10} {gc:>7}\n"
            )
            total_count += count
            total_size += size
            total_allocated += allocated
            total_gc += gc
            shown += 1

            if not details:
                continue

            cache_head = cache["list"].address
            enumerated = 0
            for msg in iterate_list(cache_head, message_type):
                enumerated += 1
                msg_address = int(msg.address)
                data = msg["data"]
                start = int(data["start"])
                pos = int(data["pos"])
                end = int(data["end"])
                capacity = end - start if start and end else 0
                used = pos - start if start and pos else 0

                gdb.write(
                    f"  msg={msg_address:#x} type={int(msg['type'])} "
                    f"refs={int(msg['refs'])} owner={int(msg['machine_id'])} "
                    f"capacity={capacity} used_at_free={used} "
                    f"data={start:#x}\n"
                )

            if enumerated != count:
                gdb.write(
                    f"  warning: cache count says {count}, "
                    f"list contains {enumerated}\n"
                )

        gdb.write(
            f"TOTAL machines={shown} cached={total_count} "
            f"cache_bytes={total_size} allocated={total_allocated} "
            f"freed={total_gc}\n"
        )


class MemoryProfileCommand(gdb.Command):
    """Show MM_MEM_PROF allocation/free counters by machine and coroutine."""

    def __init__(self):
        super().__init__("info mmalloc", gdb.COMMAND_STATUS)

    def invoke(self, args, from_tty):
        argv = gdb.string_to_argv(args)
        if len(argv) > 1:
            raise gdb.GdbError("usage: info mmalloc [machine-name-substring]")
        name_filter = argv[0] if argv else None

        try:
            manager = gdb.parse_and_eval("machinarium.machine_mgr")
        except gdb.error as error:
            raise gdb.GdbError(
                "can't read machinarium.machine_mgr; load the matching "
                "Odyssey binary and debug symbols"
            ) from error

        machine_type = gdb.lookup_type("struct mm_machine")
        coroutine_type = gdb.lookup_type("struct mm_coroutine")
        has_profile_counters = any(
            field.name == "allocated_bytes" for field in machine_type.fields()
        )
        if not has_profile_counters:
            gdb.write(
                "MM_MEM_PROF counters are absent; rebuild with "
                "make build_relmemprof and reproduce the workload.\n"
            )
            return

        machine_head = manager["list"].address
        total_allocated = 0
        total_freed = 0
        shown = 0
        gdb.write("id   machine              allocated      freed         net\n")

        for machine in iterate_list(
            machine_head, machine_type, "link", 100000
        ):
            name = read_string(machine["name"])
            if name_filter and name_filter not in name:
                continue

            machine_allocated = int(machine["allocated_bytes"])
            machine_freed = int(machine["freed_bytes"])
            gdb.write(
                f"{int(machine['id']):<4} {name[:20]:<20} "
                f"{machine_allocated:>12} {machine_freed:>12} "
                f"{machine_allocated - machine_freed:>12}\n"
            )
            total_allocated += machine_allocated
            total_freed += machine_freed
            shown += 1

            scheduler = machine["scheduler"]
            main_coro = scheduler["main"]
            main_allocated = int(main_coro["allocated_bytes"])
            main_freed = int(main_coro["freed_bytes"])
            if main_allocated or main_freed:
                gdb.write(
                    f"  main coroutine   {main_allocated:>12} "
                    f"{main_freed:>12} "
                    f"{main_allocated - main_freed:>12}\n"
                )
                total_allocated += main_allocated
                total_freed += main_freed

            for list_name in ("list_active", "list_ready"):
                coro_head = scheduler[list_name].address
                for coroutine in iterate_list(coro_head, coroutine_type):
                    coro_allocated = int(coroutine["allocated_bytes"])
                    coro_freed = int(coroutine["freed_bytes"])
                    try:
                        coro_name = coroutine["name"].string()
                    except gdb.error:
                        coro_name = ""
                    if not coro_name:
                        coro_name = list_name[5:]
                    gdb.write(
                        f"  coro {int(coroutine['id']):<6} {coro_name[:16]:<16} "
                        f"{coro_allocated:>12} {coro_freed:>12} "
                        f"{coro_allocated - coro_freed:>12}\n"
                    )
                    total_allocated += coro_allocated
                    total_freed += coro_freed

        gdb.write(
            f"TOTAL machines={shown} allocated={total_allocated} "
            f"freed={total_freed} net={total_allocated - total_freed}\n"
        )


MessageCacheCommand()
MemoryProfileCommand()

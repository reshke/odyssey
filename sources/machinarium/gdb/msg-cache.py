"""Inspect machinarium message caches in a live process or core.

Load from GDB with:
    source /path/to/odyssey/sources/machinarium/gdb/msg-cache.py

Commands:
    info msgcache                   summary for every machinarium machine
    info msgcache --details         print every cached message buffer
    info msgcache worker            show machines whose name contains 'worker'
    info msgcache --details worker  detailed output for worker machines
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
        machine_pointer_type = machine_type.pointer()
        list_pointer_type = gdb.lookup_type("struct mm_list").pointer()
        message_type = gdb.lookup_type("struct mm_msg")
        message_pointer_type = message_type.pointer()
        machine_link_offset = field_offset(machine_type, "link")
        message_link_offset = field_offset(message_type, "link")

        machine_head = manager["list"].address
        machine_head_address = int(machine_head)
        link_address = int(machine_head.dereference()["next"])

        total_count = 0
        total_size = 0
        total_allocated = 0
        total_gc = 0
        shown = 0

        gdb.write(
            "id   machine              cached  cache_bytes  allocated  freed\n"
        )

        visited_machines = 0
        while link_address != machine_head_address:
            visited_machines += 1
            if visited_machines > 100000:
                raise gdb.GdbError("machine list appears to be corrupt")

            machine_address = link_address - machine_link_offset
            machine = gdb.Value(machine_address).cast(
                machine_pointer_type
            ).dereference()
            name = read_string(machine["name"])
            link_address = int(
                gdb.Value(link_address)
                .cast(list_pointer_type)
                .dereference()["next"]
            )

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
            cache_head_address = int(cache_head)
            msg_link_address = int(cache_head.dereference()["next"])
            enumerated = 0
            while msg_link_address != cache_head_address:
                enumerated += 1
                if enumerated > 1000000:
                    gdb.write("  message list appears to be corrupt\n")
                    break

                msg_address = msg_link_address - message_link_offset
                msg = gdb.Value(msg_address).cast(
                    message_pointer_type
                ).dereference()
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

                msg_link_address = int(
                    gdb.Value(msg_link_address)
                    .cast(list_pointer_type)
                    .dereference()["next"]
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


MessageCacheCommand()

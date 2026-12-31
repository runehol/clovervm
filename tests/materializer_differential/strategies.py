"""Bounded, valid materializer inputs for the host Hypothesis campaign."""

from dataclasses import dataclass, field

from hypothesis import strategies as st


# Split the negative FP range evenly so both areas fit after alignment.
STACK_CELLS = st.one_of(
    st.tuples(st.just("incoming_parameter"), st.integers(2, 2**28 - 1)),
    st.tuples(st.just("frame_header"), st.integers(0, 1)),
    st.tuples(st.just("spill_slot"), st.integers(-(2**27), -1)),
    st.tuples(st.just("outgoing_call_argument"), st.integers(0, 2**27 - 1)),
)


@dataclass
class Locations:
    """Each slot index names one unique (area, offset) cell."""

    registers: dict[str, list[str]]
    slots: range
    writable: list[int]
    types: dict[int, str] = field(default_factory=dict)

    def fork(self):
        return Locations(self.registers, self.slots, self.writable, self.types.copy())

    def available(self, cls):
        return [i for i in self.slots if self.types.get(i, cls) == cls]

    @staticmethod
    def stack(index, cls):
        return f"{cls}stack{index}"

    def arbitrary(self, draw, bound):
        pool = self.registers["x"] + self.registers["d"] + self.writable
        destinations = draw(st.lists(st.sampled_from(pool), unique=True, max_size=bound))
        phase = []
        # Bind reads immediately so all readers agree. Defer every write
        # until the complete phase has read the incoming state.
        for dst in destinations:
            if isinstance(dst, int):
                dst = self.stack(dst, draw(st.sampled_from("xd")))
            cls = dst[0]
            src = draw(st.sampled_from(self.registers[cls] + self.available(cls)))
            if isinstance(src, int):
                self.types[src] = cls
                src = self.stack(src, cls)
            phase.append([dst, src])
        return phase

    def targeted(self, draw, bound):
        cls = draw(st.sampled_from("xd"))
        other = "d" if cls == "x" else "x"
        # Targeted swaps and cycles can write either endpoint.
        slots = [i for i in self.available(cls) if i in self.writable]
        pairs = [(a, b) for a in slots for b in self.available(other)
                 if a != b and b in self.writable]
        choices = ["cycle", "fanout"]
        if bound >= 4:
            choices.append("disjoint")
        if slots:
            choices.extend(["mixed", "retype"])
        if pairs:
            choices.append("mixed_cycle")
            if bound >= 4:
                choices.append("opposing")
        if len(slots) >= 2:
            choices.append("stack")
        if len(slots) >= 3 and bound >= 3:
            choices.append("blocked")
        kind = draw(st.sampled_from(choices))
        a, b, c, d = draw(st.permutations(self.registers[cls]))
        if kind == "cycle":
            if bound >= 3 and draw(st.booleans()):
                return [[a, b], [b, c], [c, a]]
            return [[a, b], [b, a]]
        if kind == "disjoint":
            return [[a, b], [b, a], [c, d], [d, c]]
        if kind == "fanout":
            src = self.stack(draw(st.sampled_from(slots)), cls) if slots else c
            return [[a, src], [b, src]]
        if kind in ("mixed_cycle", "opposing"):
            left, right = draw(st.sampled_from(pairs))
            read_left = self.stack(left, cls)
            read_right = self.stack(right, other)
            write_left = self.stack(left, other)
            write_right = self.stack(right, cls)
            if kind == "mixed_cycle":
                return [[write_right, read_left], [write_left, read_right]]
            u, v = self.registers[other][:2]
            return [[a, read_left], [write_left, u], [v, read_right], [write_right, b]]
        offsets = draw(st.permutations(slots))
        first = self.stack(offsets[0], cls)
        if kind == "retype":
            return [[self.stack(offsets[0], other), self.registers[other][0]], [a, first]]
        if kind == "mixed":
            return [[a, first], [first, a]]
        second = self.stack(offsets[1], cls)
        if kind == "stack":
            return [[first, second], [second, first]]
        third = self.stack(offsets[2], cls)
        return [[second, first], [third, a], [a, first]]


@st.composite
def valid_fixtures(draw, *, max_blocks=5, max_body=4, max_phases=3, max_assignments=6):
    if max_blocks < 1 or min(max_body, max_phases, max_assignments) < 0:
        raise ValueError("need at least one block and nonnegative body, phase and assignment bounds")

    scratch = {}
    registers = {}
    for cls, name in (("x", "gpr"), ("d", "simd")):
        numbers = draw(st.lists(st.integers(0, 63), min_size=6, max_size=6, unique=True))
        scratch[name] = {"saved": numbers[0], "temporary": numbers[1]}
        registers[cls] = [f"{cls}{n}" for n in numbers[2:]]
    cells = draw(st.lists(STACK_CELLS, max_size=6, unique=True))

    # Both argument areas can have writable cells at the same displacement.
    pair = None
    if len(cells) <= 4 and draw(st.booleans()):
        used = {index for _, index in cells}
        index = draw(st.integers(4, 2**27 - 1).filter(lambda i: i not in used))
        pair = len(cells), len(cells) + 1
        cells.extend([("incoming_parameter", index), ("outgoing_call_argument", index)])
    slots = [{"kind": kind, "byte_offset": index * 8} for kind, index in cells]
    writable = [i for i, slot in enumerate(slots) if slot["kind"] != "frame_header"]
    ids = draw(st.lists(st.integers(0, 65535), min_size=1, max_size=max_blocks, unique=True))
    topology = []
    for block_id in ids:
        targets = draw(st.lists(st.sampled_from(ids), max_size=2))
        topology.append((block_id, draw(st.integers(0, max_body)), targets))

    def fresh():
        return Locations(registers, range(len(slots)), writable)

    def sequence(locations):
        phases = []
        count = draw(st.integers(0, max_phases))
        if count >= 2 and max_assignments and pair and draw(st.booleans()):
            i, j = pair
            phases = [[[f"xstack{i}", registers["x"][0]]],
                      [[f"xstack{j}", f"xstack{i}"]]]
            locations.types[i] = locations.types[j] = "x"
        while len(phases) < count:
            if max_assignments >= 2 and draw(st.booleans()):
                phase = locations.targeted(draw, max_assignments)
            else:
                phase = locations.arbitrary(draw, max_assignments)
            for dst, src in phase:
                if src[1:].startswith("stack"):
                    locations.types[int(src[6:])] = src[0]
            for dst, _ in phase:
                if dst[1:].startswith("stack"):
                    locations.types[int(dst[6:])] = dst[0]
            phases.append(phase)
        return phases

    blocks = []
    instruction_id = draw(st.integers(0, 65535))
    for block_id, count, targets in topology:
        locations = fresh()
        entry = sequence(locations)
        body = []
        for _ in range(count):
            body.append({"id": instruction_id, "before": sequence(locations)})
            instruction_id += 1
            locations = fresh()
        kind = ("terminal", "unconditional_branch", "conditional_branch")[len(targets)]
        term = {"kind": kind, "id": instruction_id, "before": sequence(locations)}
        instruction_id += 1
        if targets:
            exit_locations = fresh()
            if max_phases and max_assignments >= 2 and draw(st.booleans()):
                # Repeat an exit swap on just one arm, cancelling it there.
                a, b = draw(st.permutations(registers[draw(st.sampled_from("xd"))]))[:2]
                term["exit"] = [[[a, b], [b, a]]]
                cancel = draw(st.integers(0, len(targets) - 1))
                transfers = [[[[a, b], [b, a]]] if i == cancel else [] for i in range(len(targets))]
            else:
                term["exit"] = sequence(exit_locations)
                transfers = [sequence(exit_locations.fork()) for _ in targets]
            edges = [{"target": target, "transfers": phases}
                     for target, phases in zip(targets, transfers)]
            if len(edges) == 1:
                term.update(edges[0])
            else:
                term["true"], term["false"] = edges
        blocks.append({"id": block_id, "entry": entry, "body": body, "terminator": term})
    return {"version": 3, "scratch": scratch, "stack_slots": slots, "blocks": blocks}

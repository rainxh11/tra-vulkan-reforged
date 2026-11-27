"""Generate reviewed operand patches for the known TRA save-manager layout.

Requires Capstone and the retained REA/Ghidra function exports. Only native
manager field displacements move; save/profile payload fields and sizes do not.
"""
import hashlib
import json
import re
import struct
from pathlib import Path
import capstone as cs

ROOT = Path(__file__).resolve().parents[1]
image = (ROOT / 'output/release/tra.exe').read_bytes()
pe, = struct.unpack_from('<I', image, 60)
optional = pe + 24
count, = struct.unpack_from('<H', image, pe + 6)
table = optional + struct.unpack_from('<H', image, pe + 20)[0]
sections = [struct.unpack_from('<IIII', image, table + index * 40 + 8) for index in range(count)]
DELTA = 50 * 0x37c


def read(address, size):
    rva = address - 0x400000
    for virtual, start, raw_size, raw in sections:
        if start <= rva < start + max(virtual, raw_size):
            return image[raw + rva - start:raw + rva - start + size]
    raise ValueError(hex(address))


decoder = cs.Cs(cs.CS_ARCH_X86, cs.CS_MODE_32)
decoder.detail = True
patches = {}
coverage = []


def add(instruction, offset, size, old, new, reason):
    address = instruction.address + offset
    assert read(address, size) == old.to_bytes(size, 'little')
    record = dict(rva=address - 0x400000, size=size, old=old, new=new,
                  instruction=f'{instruction.mnemonic} {instruction.op_str}', reason=reason)
    assert address not in patches or patches[address] == record
    patches[address] = record


for path in sorted((ROOT / 'analysis/decompiled/functions').glob('*.c')):
    source = path.read_text()
    start = int(path.stem, 16)
    member = (0x5be440 <= start <= 0x5c2780 or 0xc78ab5 <= start < 0xc7a140) and 'in_ECX' in source
    # Three native loading-loop reads obtain the object through its singleton getter.
    external = start == 0x4e8be0
    allocation = start == 0xc79c5f
    if not (member or external or allocation):
        continue
    ranges = re.findall(r'// range: (0x[0-9a-f]+)-(0x[0-9a-f]+)', source)
    instructions = []
    for begin, finish in ranges:
        begin, finish = int(begin,16), int(finish,16)+1
        decoded = list(decoder.disasm(read(begin, finish-begin), begin))
        assert decoded and decoded[-1].address + decoded[-1].size == finish, path.name
        coverage.append(dict(function=hex(start),start=hex(begin),end=hex(finish),decoded_end=hex(decoded[-1].address+decoded[-1].size)))
        instructions.extend(decoded)
    ebp_is_this = False
    for instruction in instructions:
        operands = instruction.operands
        if instruction.mnemonic == 'mov' and len(operands) == 2 and operands[0].type == cs.x86.X86_OP_REG and operands[0].reg == cs.x86.X86_REG_EBP:
            ebp_is_this = operands[1].type == cs.x86.X86_OP_REG and operands[1].reg == cs.x86.X86_REG_ECX
        for operand in operands:
            if operand.type != cs.x86.X86_OP_MEM or not (member or external):
                continue
            memory = operand.mem
            if memory.base in (0, cs.x86.X86_REG_ESP) or (memory.base == cs.x86.X86_REG_EBP and not ebp_is_this):
                continue
            if 0xae68 <= memory.disp < 0x7d028:
                assert instruction.disp_size == 4
                assert not external or memory.disp == 0x13728
                add(instruction, instruction.disp_offset, 4, memory.disp, memory.disp + DELTA, 'manager-field')
        if member and instruction.mnemonic == 'add' and len(operands) == 2 and operands[0].type == cs.x86.X86_OP_REG and operands[1].type == cs.x86.X86_OP_IMM and operands[1].imm in (0x13744, 0x7c9f4, 0xb108):
            add(instruction, instruction.imm_offset, 4, operands[1].imm, operands[1].imm + DELTA, 'manager-address')
        if start in (0x5c0830, 0xc798ec, 0xc79946) and instruction.mnemonic == 'cmp' and len(operands) == 2 and ((operands[0].type == cs.x86.X86_OP_MEM and operands[0].mem.disp == 0x2c) or (start == 0xc79946 and operands[0].type == cs.x86.X86_OP_REG and operands[0].reg == cs.x86.X86_REG_EAX)) and operands[1].type == cs.x86.X86_OP_IMM and operands[1].imm == 50:
            assert instruction.imm_size == 1
            add(instruction, instruction.imm_offset, 1, 50, 100, 'save-capacity')
        if start == 0x5c0830 and instruction.mnemonic == 'mov' and len(operands) == 2 and operands[1].type == cs.x86.X86_OP_IMM and operands[1].imm == 0x2b8e:
            add(instruction, instruction.imm_offset, 4, 0x2b8e, 0x571c, 'clear-save-array')
        if allocation and instruction.mnemonic == 'push' and operands[0].type == cs.x86.X86_OP_IMM and operands[0].imm == 0x7d028:
            add(instruction, instruction.imm_offset, 4, 0x7d028, 0x7d028 + DELTA, 'manager-allocation')

# REA labels these three entry points as code labels rather than functions, so
# they are absent from decompile_all. They are live save-manager handlers:
# the busy predicate, the consume-change flag, and the Yes/No button callback.
# In particular, leaving the callback on the old task offset silently writes
# into the enlarged save table and neither confirmation choice can proceed.
label_ranges = [(0x5bf380, 0x5bf390), (0x5bf840, 0x5bf857),
                (0x5bfc20, 0x5bfc31)]
for begin, end in label_ranges:
    decoded = list(decoder.disasm(read(begin, end-begin), begin))
    assert decoded[-1].address + decoded[-1].size == end
    coverage.append(dict(function=hex(begin), start=hex(begin), end=hex(end),
                         decoded_end=hex(end), source='reviewed-native-label'))
    for instruction in decoded:
        for operand in instruction.operands:
            if operand.type == cs.x86.X86_OP_MEM and operand.mem.base in (
                    cs.x86.X86_REG_ECX, cs.x86.X86_REG_EDI) and 0xae68 <= operand.mem.disp < 0x7d028:
                add(instruction, instruction.disp_offset, 4, operand.mem.disp,
                    operand.mem.disp + DELTA, 'manager-label-field')

records = sorted(patches.values(), key=lambda record: record['rva'])
assert sum(x['reason']=='save-capacity' for x in records) == 3
assert sum(x['reason']=='manager-allocation' for x in records) == 1
assert sum(x['reason']=='clear-save-array' for x in records) == 1
assert sum(x['reason']=='manager-address' for x in records) == 5
assert sum(x['reason']=='manager-field' for x in records) > 200
assert sum(x['reason']=='manager-label-field' for x in records) == 4
output = ['// Generated by generate_save_slots_patch.py from retained REA function ranges.',
          '// Insert 50 native 0x37c-byte save records; retain the disk formats.',
          'inline constexpr SlotPatch slotPatches[]{']
for record in records:
    output.append('    {0x%x, 0x%x, 0x%x, %d}, // %s' % (record['rva'], record['old'], record['new'], record['size'], record['reason']))
output.append('};\n')
(ROOT / 'tools/tra_save_slots_patch.inc').write_text('\n'.join(output))
evidence = ROOT / 'analysis/save-slots'
evidence.mkdir(exist_ok=True)
(evidence / 'patch-manifest.json').write_text(json.dumps(dict(source_sha256=hashlib.sha256(image).hexdigest(),
    record_bytes=0x37c,old_capacity=50,new_capacity=100,layout_delta=DELTA,
    old_object_bytes=0x7d028,new_object_bytes=0x7d028+DELTA,patches=records,coverage=coverage), indent=2)+'\n')
print('Generated',len(records),'verified operand patches. Layout delta:',hex(DELTA))
print('Truncated linear decode ranges:',[x for x in coverage if x['end']!=x['decoded_end']])

# Experiments on the test ROMs

Made while the APU and DMA were rewritten, Dec 22, 2026. Each: what the notes leave open, what was tried, what the ROMs say. Mode: Exact and Fast unless said.

1. **Where in a cycle the CPU samples /NMI and /IRQ**, in arqNES's coordinates (clock 0 = the access lands, M2 rises at 7). From cpu-cycle-order.md
   section 2, phi2's end is about clock 2.5 (M2's rise at 4.5 of 12, minus 7, wrapped), so 3 was tried first, for both inputs.
   - NMI: 3 and 4 pass vbl_nmi_timing, ppu_vbl_nmi (but the known 10-even_odd_timing in Exact) and cpu_interrupts_v2. 5 and 6 fail
     ppu_vbl_nmi 05-08, vbl_nmi_timing 5-7, nmi_and_brk.
   - IRQ (the MMC3's, from the PPU's A12): 3 and 4 fail mmc3_test_2 4-scanline_timing with code 3 (seen too late); 5 to 8 pass; 9 fails with code 2.
   **Kept: NMI 3, IRQ 8.**
   - Why 3 (corrected Dec 22, 20:35; it was 4, with no reason written down): the derivation gives 2.5, so the first whole clock after it. Nothing speaks for 4.
     On NTSC the ROMs can't tell them apart: at the power-on alignment the PPU has a full step on clocks 0, 4 and 8 of a CPU cycle and a half step on 2, 6 and 10,
     so nothing happens on clock 3, and a sample before it and one after it see the same. 5 takes in the full step on clock 4, which is why it fails. The same holds for a
     Dendy (15 clocks to 5) and the fast CPU mode. Only on PAL (16 to 5) do 3 and 4 differ, one cycle in five, and there's no PAL ROM that shows it: nmi_sync's
     demo_pal (header set to PAL) gives the same pictures with 3, 4 and 5.
   - Rerun with 3: the whole of nes-test-roms in Fast, Balanced and Exact, the NMI tests among them: all 789 results
     (text, picture, RAM and sound) as with 4, and AccuracyCoin 132, 147, 147.
   - IRQ 8: the hardware takes both inputs at once, so this difference stands for delays between the PPU's steps and its pins in arqNES's model, not for something in
     the CPU. 8 rather than 5-7, because no register access passes it: the board and the APU never run inside one.
2. **dma.md, open question 1: a DMA reads memory and a controller port at once.** Tried on AccuracyCoin "DMC DMA Bus Conflicts" (Exact), for the bits
   both drive (0-4): AND, OR, memory alone, the port on bit 0 only, AND on bit 0 only: all FAIL 2. The port wins on bits 0-4, memory's bits 5-7 stay: PASS.
3. **Frame counter at power-on and reset**: state 0 is put on the first get, as the die reading has it. That makes the pretended $4017 write 10 cycles
   before the first instruction (9 or 10 after a soft reset, by phase). apu_reset and blargg 2005's 09 pass.
4. **SHA, SHX, SHY, TAS with a DMA halting the read before the write** (dma.md, question 8): the AND with the high byte + 1 drops out, for the value and for
   the high address byte after a page crossing. AccuracyCoin (Balanced and Exact, all tests), by which of the two the DMA frees:
   - both: 147 of 147. The value only, the address byte still ANDed: 147 too. The address byte only, the value still ANDed: 142, the five opcodes fail.
   So the ROM settles the value's part. **The address byte's part is inferred, not measured**: without a DMA the high address byte after a crossing is the value
   that's on the bus (the value ANDed), so with one it's taken to be that value too. A test would be SHX or SHY with an index that crosses a page and a sample's DMA on the
   read before the write, looking at which page was written.
5. **DMC timer at power-on**: first output clock on the 512th put (the notes' die reading). No ROM contradicts it; none singles it out.
6. **The halves of the APU's clock while it stands still (overclock)**: no hardware does this, so nothing to measure. dma.md's rule 1 (get and put alternate without
   exception) is kept for the DMA, and extra time is a whole number of APU clocks, so DMA is in step with the APU before, in and after it. tests/machinetest.c checks it.

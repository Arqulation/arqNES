# One frame of a VS. DualSystem

Behaviour notes for a clean-room rewrite. Everything below is what arqNES does today. Where another
source says something else, the difference is listed near the end. arqNES's behaviour is the one to
reproduce.

## What the routine does

A VS. DualSystem is two complete consoles in one cabinet: the main board and the second board. The
emulator holds them as two console instances. The frame routine runs one frame of the main board.
While it does, it keeps the second board's CPU close to the main CPU, counted in CPU cycles. A
frame ends when the main board's PPU reaches the start of vertical blank.

The routine takes the main console (which knows its partner) and a picture buffer owned by the
caller. That buffer holds the second board's last finished picture: 256 by 240 pixels, in the same
16-bit format as a console's own frame buffer. The main board's picture stays in the main console's
own frame buffer.

## One frame, against the single-board frame

The main board's frame follows the single console's frame routine in src/nes.c (cheats, the
end-of-frame flag, the sample count, the loop of CPU steps with the PPU brought up to the CPU when
its lag reaches the quiet threshold, and the board, APU and audio work at the end). The differences:

| Single console | DualSystem |
|---|---|
| Cheats run for the one console. | Cheats run for the main console only, never the second. |
| Its own sample count is set to zero. | Both consoles' sample counts are set to zero. The second console's end-of-frame flag is not cleared at the start. |
| The quiet cycles are settled only once none of the step's quiet budget is left. | The main console's quiet cycles are settled after every step, so its cycle count is up to date before the second board is compared with it. |
| Nothing else happens between steps. | After each main step, with its PPU check, the second board catches up (next section). The pass in which the main board reaches vertical blank still finishes its catch-up before the loop ends. |
| One more settle after the loop, then board, APU and audio. | No settle after the loop. Board, APU and audio for the main console, then the same three for the second. |

Source: arqNES's current behaviour, no other source found.

## The rule for running the second CPU

Each console counts CPU cycles since its last hard reset. After each main step (and its settle
and PPU check), compare the two counts.

| Main count minus second count | What happens |
|---|---|
| 6 or more | The second CPU takes steps, one at a time, until the difference is 5 or less. |
| 5 or less, or negative (the second is ahead) | The second CPU does not run in this pass. |

So the slack is 5 CPU cycles. The second CPU is allowed to be up to 5 cycles behind the main CPU
at the end of a pass. It runs whole steps, so it can end up ahead: a step that starts 6 cycles
behind and lasts 7 cycles leaves it 1 cycle ahead. A long step, such as one with a sprite DMA in
it, can leave it hundreds of cycles ahead. The main CPU then takes several steps before the second
runs again.

Each step of the second CPU is handled as the main board's steps are: the step, its quiet cycles
settled, and its PPU brought up to its CPU when the lag reaches the threshold. Then, if the second
console's end-of-frame flag is set, it is cleared and the second console's whole frame buffer is
copied into the caller's picture buffer. The cycle counts are compared again before any further
step.

Details of the count and the copy:

- The counts start equal. A hard reset of the DualSystem hard-resets both consoles, and a hard
  reset sets each count to 0. A soft reset resets both consoles and keeps both counts. Save states
  hold both counts.
- The counts include every CPU cycle: DMA stalls, interrupt entry, and cycles the CPU core skips
  ahead through, once settled.
- The second console's end-of-frame flag is cleared only at a copy, never at the start of a frame.
  If that flag were set outside the loop, the copy would happen after the next step the second CPU
  takes.
- The copy can happen at any point in the main frame, or not at all in a given call. The two
  boards' vertical blanks fall at slightly different times. When the second board reaches its
  vertical blank after the main frame has ended, the copy comes in the next call. Either way the
  caller's buffer always holds the second board's last whole picture, never a half-drawn one.
- If the second board reaches vertical blank more than once in one call, each time copies, and the
  last copy is what the caller keeps. Normally this does not happen. It can with the frontend's
  overclock option, which the frontend sets on the main console only: the main frame then has
  extra lines, the main CPU runs on through them, and the second board, which has no extra lines,
  can finish more than one picture in that time.

Source: arqNES's current behaviour, no other source found. See below for what MAME and NESdev say
about keeping the two CPUs together.

## What the routine does not do

- It does not touch the link between the boards. The $4016 bit 1 signal (which raises or drops the
  other board's IRQ and, from the main board, gives the shared 2 KB RAM at $6000-$7FFF to one side
  or the other) is handled when a board writes $4016, not here.
- It does not mix the two boards' sound. It leaves two separate sample streams; the frontend mixes
  them afterwards.
- It does not apply cheats to the second board.
- It does not reset or re-align the boards if they drift; the cycle rule is the only coupling.

## Where other sources differ

| Source | What it says | arqNES today |
|---|---|---|
| NESdev Wiki, Vs. System, "Synchronization" | The main CPU, main PPU, second CPU and second PPU are all fed by the same clock and leave reset together. The two PPUs are always perfectly in step: same fetches on the same PPU cycle, NMI at the same time. | Same clock rate, but the two CPUs are only kept within the 5-cycle rule above, and the second can run ahead by a step. The PPUs follow their own CPUs, so they are not exactly in step. |
| MAME vsnes.cpp:2558 and 2561 | Both CPUs run from the same clock. | Same rate. |
| MAME vsnes.cpp:2564-2565 | Uses the finest interleave MAME has between the two CPUs (a "perfect quantum" on the main CPU). The comment says one game needs this to keep the two screens in step. | A 5-cycle slack, checked after each main step. |
| MAME vsnes.cpp:2593-2594 | Main CPU's sound to the left speaker, second CPU's to the right. | Not part of this routine. The arqNES frontend averages the two streams into one. |

## The framework the new code plugs into

The DualSystem loader builds two console instances from one image, links each to the other, gives
both the shared RAM, and sets the starting state of the $4016 link. The frame routine only uses
what each console already provides: cpuStep (one CPU instruction, with any interrupt entry and any
cycles the CPU core skips ahead through); cpuSettle (brings the clocks and the CPU cycle count up to
the quiet cycles a step ran without counting them, so the count must be read after it); nesPpuSync
(runs the PPU up to the CPU), called only when the console's PPU lag has reached its PPU quiet
threshold; the CPU's cycle count; each console's frameDone flag, which the PPU sets at the first dot
of the vertical blank line; frameBuffer; nesCheatFrame with the cheat count; the per-frame sample
count; nesBoardSync, nesApuSync and apuFlushAudio for the end of the frame. The CPU core already
refuses to skip through idle self-jumps on either console of a DualSystem, but it can still skip
through a loop that polls the PPU status register, so one main step can span many cycles; the
second board then catches up over many steps in the same pass. The caller (the libretro frontend)
owns the second board's picture buffer, keeps it from frame to frame, and stores it in save states.

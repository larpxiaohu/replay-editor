# The game's own animations on actors

What a player can do on the Director page with a person selected, under **Animation**: press a ready-made one (stand, arms crossed, hands on hips, talk, laugh, shrug, point, wave, cheer, on the phone, read the phone, selfie, smoke, drink, dance, move to the music, hands up, sit on the ground, lean on a railing), repeat it or play it once, stay in its last picture, change its speed, stop it. Only what this game has can be pressed. Under **All animations of the game** every group can be opened by number or name; a click on an animation shows it on the actor at once, and **Keep in my list** gives it a name of one's own (a right click takes it out again). An animation chosen before **Rehearse** starts with the rehearsal. It is recorded like everything else.

If it does not play, the page says why: not in this game, not in its group, took too long to load, sits in a vehicle, and so on.

## How it is found out what the game has

The host lists the hashes of all groups of the game (`anim_list_dicts`) and, one group at a time, the animations in it with their length (`anim_list_clips`). A ready-made one is offered only after its group and the animation in it were found. Nothing is asked before the page is opened for a person for the first time.

A hash is Jenkins' one-at-a-time over the lower-case name. A name can be turned into a hash, not the other way round: that is why most groups are shown by number.

Every animation also keeps its own name as text (`name` in `anim_list_clips`), the groups do not. All of them were listed once (host, `XIAOHU_ANIM_CENSUS=<file>`: 64,365 of 65,673 groups in six minutes), 500 were played on seven people in a row and looked at, and the ready-made ones were chosen from the pictures. They stand in `src/director/director_anims.cpp` as two numbers each. Good to know when choosing more:

- `base` is a loop without a seam; `x_trans_y` goes from one posture to another and jumps when repeated, except where both ends are the same posture (`a_trans_..`).
- The same gesture lies in several groups, one a posture: in some of them the person sits (made for a car seat or a sofa) and hangs in the air when played on the street.
- Sitting on a chair, a sofa or a car seat is measured from the seat: such a person has to be lowered by hand.
- Things in the hand (phone, cigarette, bottle) are not part of an animation.

## Files

In the scene (`.vdir`), after the actor's line. Editors before this version pass over it:

    anim=<id>|<name>|<group>|<animation>|<repeat 0/1>|<last picture 0/1>|<speed>|<seconds in>|<seconds out>

The own list is `director/animations.txt`, one a line, `name|group|animation|repeat`; group and animation are 0x numbers or names.

## Script words

    director anim <actor|selected> <choice|group/animation|any|stop> [rate=] [loop=0|1] [hold=0|1] [refuse=1]
    director animreport [name]

`any` takes one of the ready-made ones this game has, another for each actor, else the first animation of a second or more from the game's own groups. `animreport` writes `director/<name>.txt`: which choices are there, the groups read so far, and the hashes of all groups.

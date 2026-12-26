# The game's own animations on actors

What a player can do on the Director page with a person selected, under **Animation**: press a ready-made one (stand, talk, sit, lean, smoke, phone, dance, wave, hands up, aim ...), repeat it or play it once, stay in its last picture, change its speed, stop it. Only what this game has can be pressed. Under **All animations of the game** every group can be opened by number or name; a click on an animation shows it on the actor at once, and **Keep in my list** gives it a name of one's own (a right click takes it out again). An animation chosen before **Rehearse** starts with the rehearsal. It is recorded like everything else.

If it does not play, the page says why: not in this game, not in its group, took too long to load, sits in a vehicle, and so on.

## How it is found out what the game has

The host lists the hashes of all groups of the game (`anim_list_dicts`) and, one group at a time, the animations in it with their length (`anim_list_clips`). A ready-made one is offered only after its group and the animation in it were found. Nothing is asked before the page is opened for a person for the first time.

A hash is Jenkins' one-at-a-time over the lower-case name. A name can be turned into a hash, not the other way round: that is why most groups are shown by number.

## Files

In the scene (`.vdir`), after the actor's line. Editors before this version pass over it:

    anim=<id>|<name>|<group>|<animation>|<repeat 0/1>|<last picture 0/1>|<speed>|<seconds in>|<seconds out>

The own list is `director/animations.txt`, one a line, `name|group|animation|repeat`; group and animation are 0x numbers or names.

## Script words

    director anim <actor|selected> <choice|group/animation|any|stop> [rate=] [loop=0|1] [hold=0|1] [refuse=1]
    director animreport [name]

`any` takes the first ready-made one this game has, else the first animation of a second or more from the game's own groups. `animreport` writes `director/<name>.txt`: which choices are there, the groups read so far, and the hashes of all groups.

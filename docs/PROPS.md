# Props

What a player can do on the Director page, under **Props**: choose one from the shelf or take the one in the middle of the picture; place it 3.5 m in front of the camera; turn, tilt, raise and lower it; set it on the ground (while rehearsing); give it to an actor (right hand, left hand, head, chest, body) and shift and turn it there; remove it. All of it is saved in the `.vdir` scene.

## Scene file

A prop is an `actor=` line of kind 3. `parentActorId` is its holder, `seatOrSlot` the place (1 right hand, 2 left hand, 3 head, 4 chest, 5 body; -3 when nobody holds it). A second line follows:

    prop=<id>|<x>,<y>,<z>|<pitch>,<roll>,<heading>

metres and degrees relative to the bone that holds it. The position in the actor line stays where the prop stood, for when it is let go. Scenes without props are written as before; editors before this version refuse a scene that has one.

## Recordings

Up to 64 props within 60 m of the player are sampled with every scene frame. When a clip is opened, each prop's path is compared with its first place: 5 cm or 3 degrees make it a moved prop. Only moved props get a double in 3D Replay; the host hides the live object of the same model within 1.5 m of the place the clip left it at, and shows it again when the replay ends. The title's own helper object at the camera is left out everywhere.

While the Director stages a scene, its actors, cars and props are what is recorded, with their joints; the hidden living are not. They keep the puppet mark in the clip, and 3D Replay brings all of them back whatever the "near the camera" numbers say. The first actor with the player's model plays the player.

## Script words

    director cast prop [model=<hash>] [pos=x,y,z] [heading=deg] [ground]
    director pick
    director turn <actor> [up=<m>] [rot=<pitch>,<roll>,<heading>]
    director snap <actor>
    director attach <actor> <holder> <right_hand|left_hand|head|chest|body> [offset=x,y,z]
    director attach <actor> none
    director remove <actor>

## Naming a prop

`tools/prop_sightings.py` lists where recorded props are in the recorded picture; look there, and add what is certain to `src/director/prop_catalog.inc` and `props.known.*` in the language files.

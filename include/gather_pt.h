#ifndef AOE1_GATHER_PT_H
#define AOE1_GATHER_PT_H

// Building rally points, which the original game does not have.
//
// New units leave for the rally point inside the simulation, so every player's
// machine has to change it on the same turn. These send the change as a command.
//
// They are not TRIBE_Command members: more declarations in tcommand.h change
// VC5's code for unrelated functions in the modules that include it.

class RGE_Command;
class RGE_Static_Object;

// Pass a null target for a point on the ground.
void command_gather_point(RGE_Command* commands, RGE_Static_Object* building, RGE_Static_Object* target, float x, float y);
void command_clear_gather_point(RGE_Command* commands, RGE_Static_Object* building);

#endif // AOE1_GATHER_PT_H

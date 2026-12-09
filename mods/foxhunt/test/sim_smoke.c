#include <stdio.h>
#include "../sim/fh_sim.h"
int main(void) {
    for (int k = 0; k < 3; k++) {
        sim_t s; sim_meter m; sim_att a; sim_truth tr;
        sim_init(&s, 7 + k, k == 0 ? SIM_STATIC : k == 1 ? SIM_WALK : SIM_FLY, SIM_HEAD_SCAN);
        for (int i = 0; i < 20000; i++) {
            sim_step(&s, &m, &a, &tr);
            if (i % 2000 == 0) printf("k%d t=%.1f d=%.0f az=%.0f el=%.0f  db %.1f %.1f %.1f %.1f g=%.0f clip=%d%d%d%d v=%d\n", k, m.t_ms/1e3, tr.dist,
                fh_az(tr.dir)*180/FH_PI, fh_el(tr.dir)*180/FH_PI, m.db[0], m.db[1], m.db[2], m.db[3], m.gain_db, m.clip[0],m.clip[1],m.clip[2],m.clip[3], m.valid);
        }
    }
}

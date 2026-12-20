#include <revolution/mtx.h>

int native_matrix_c_contract(void) {
    const Point3d camera = {0, 0, 1};
    const Point3d target = {0, 0, 0};
    const Vec up = {0, 1, 0};
    Mtx view, normal;
    C_MTXLookAt(view, &camera, &up, &target);
    return PSMTXInvXpose(view, normal) == 1 && normal[0][0] == 1 && normal[2][3] == 0;
}

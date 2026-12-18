/* Xlib の内部のヘッダーを使うのは、この関数だけにする */
#include <X11/Xlibint.h>

/* 2 つの ID が、同じ接続で作られたものか。下位の何桁を接続の中で使うかは、サーバーが接続のときに決める */
int same_client(Display *d, XID a, XID b)
{
    return !((a ^ b) & ~d->resource_mask & 0x1fffffff);
}

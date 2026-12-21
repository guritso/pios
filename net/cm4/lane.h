typedef unsigned u32;
struct lane {
    u32 request, magic, addr, local, epoch, now, pad[2], op, size;
    u32 data[14], reply, status, tail[22];
};

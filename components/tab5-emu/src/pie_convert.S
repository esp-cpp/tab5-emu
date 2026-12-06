/*
 * PSX BGR555 (mask bit ignored) to RGB565, eight pixels a step on the P4's
 * vector extension (PIE): four 32-bit lanes of two pixels each. Per pixel
 * pair, as the scalar form:
 *   ((v & 0x001F001F) << 11) | ((v & 0x03E003E0) << 1)
 *   | ((v & 0x02000200) >> 4) | ((v >> 10) & 0x001F001F)
 * (red to the top, green's five bits doubled into six, blue to the bottom).
 * No field crosses its 16-bit half, so 32-bit lane shifts are exact.
 *
 * void tab5_bgr555_to_rgb565_pie(const uint16_t *src, uint16_t *dst, size_t groups)
 *   src, dst: 16-byte aligned; groups: runs of 8 pixels (> 0)
 * Uses a0-a5 (the vector instructions take x8-x15) and q0-q7.
 */
    .text
    .align 2
    .global tab5_bgr555_to_rgb565_pie
    .type tab5_bgr555_to_rgb565_pie, @function
tab5_bgr555_to_rgb565_pie:
    addi    sp, sp, -16
    li      a3, 0x001F001F
    sw      a3, 0(sp)
    li      a3, 0x03E003E0
    sw      a3, 4(sp)
    li      a3, 0x02000200
    sw      a3, 8(sp)
    mv      a4, sp
    esp.vldbc.32.ip q5, a4, 4      /* q5 = 0x001F001F in every lane */
    esp.vldbc.32.ip q6, a4, 4      /* q6 = 0x03E003E0 */
    esp.vldbc.32.ip q7, a4, 4      /* q7 = 0x02000200 */
1:
    esp.vld.128.ip  q0, a0, 16     /* eight pixels */
    esp.andq        q1, q0, q5     /* red */
    esp.andq        q2, q0, q6     /* green */
    esp.andq        q3, q0, q7     /* green's top bit */
    li              a5, 11
    esp.movx.w.sar  a5
    esp.vsl.32      q1, q1
    li              a5, 1
    esp.movx.w.sar  a5
    esp.vsl.32      q2, q2
    li              a5, 4
    esp.movx.w.sar  a5
    esp.vsr.u32     q3, q3
    li              a5, 10
    esp.movx.w.sar  a5
    esp.vsr.u32     q4, q0         /* blue down */
    esp.andq        q4, q4, q5
    esp.orq         q1, q1, q2
    esp.orq         q3, q3, q4
    esp.orq         q1, q1, q3
    esp.vst.128.ip  q1, a1, 16
    addi            a2, a2, -1
    bnez            a2, 1b
    addi    sp, sp, 16
    ret
    .size tab5_bgr555_to_rgb565_pie, .-tab5_bgr555_to_rgb565_pie

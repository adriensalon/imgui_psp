.section .rodata
.balign 16
.global wheat_field_pixels
.type wheat_field_pixels, @object
wheat_field_pixels:
    .incbin WHEAT_FIELD_ASSET
.size wheat_field_pixels, . - wheat_field_pixels

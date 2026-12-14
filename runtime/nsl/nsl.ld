SECTIONS
{
  . = 0x1000;
  .nsl : {
    *(.text*)
    *(.rdata*)
    *(.rodata*)
    *(.data*)
    *(.bss*)
    *(.pdata*)
    *(.xdata*)
    *(*)
  }
}

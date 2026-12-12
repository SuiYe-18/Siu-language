SECTIONS
{
  . = 0x1000;
  .nre : {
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
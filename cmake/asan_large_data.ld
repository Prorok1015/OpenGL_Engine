/* .gcc_except_table reaches DW.ref pointers with 32 bits, so they must not stay in .ldata, which lies after .bss. */
SECTIONS
{
	.data.dw_ref : { *(.ldata.DW.ref.*) }
}
INSERT AFTER .data;

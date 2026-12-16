import emccanon
from interpreter import INTERP_OK


def out_of_range_tools(self, **words):
    """Report what emccanon.GET_EXTERNAL_TOOL gives for tool numbers that
    are not in the table: an empty entry, wear included."""
    for toolno in (-1, 100000):
        t = emccanon.GET_EXTERNAL_TOOL(toolno)
        w = t.wear_offset
        emccanon.MESSAGE("out-of-range %d: toolno %d wear %r"
                         % (toolno, t.toolno,
                            [w.tran.x, w.tran.y, w.tran.z, w.a, w.b, w.c,
                             w.u, w.v, w.w]))
    return INTERP_OK

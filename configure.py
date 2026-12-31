# vim: set sts=2 ts=8 sw=2 tw=99 et:
import sys
from ambuild2 import run

parser = run.BuildParser(sourcePath=sys.path[0], api='2.2')
parser.options.add_argument('--hl2sdk-root', type=str, dest='hl2sdk_root', default=None)
parser.options.add_argument('--hl2sdk-manifest-path', type=str, dest='hl2sdk_manifest', default=None)
parser.options.add_argument('--sm-path', type=str, dest='sm_path', default=None)
parser.options.add_argument('--mms-path', type=str, dest='mms_path', default=None)
parser.options.add_argument('--enable-debug', action='store_const', const='1', dest='debug')
parser.options.add_argument('--enable-optimize', action='store_const', const='1', dest='opt')
parser.options.add_argument('-s', '--sdks', default='bms', dest='sdks')
parser.options.add_argument('--targets', type=str, dest='targets', default='x86')
parser.Configure()

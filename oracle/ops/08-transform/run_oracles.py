#!/usr/bin/env python3
"""Run the independent transform reference self-checks without writing reports."""
import argparse
import sys
import unittest

sys.dont_write_bytecode=True
import selfcheck

def main(argv=None):
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--quiet',action='store_true')
    args=parser.parse_args(argv)
    suite=unittest.defaultTestLoader.loadTestsFromModule(selfcheck)
    result=unittest.TextTestRunner(verbosity=1 if args.quiet else 2).run(suite)
    return 0 if result.wasSuccessful() else 1

if __name__=='__main__':
    raise SystemExit(main())

import os
import unittest


class Dies(unittest.TestCase):
    def test_passes(self):
        pass

    def test_dies(self):
        os._exit(0)  # planted: the worker running it ends without a result

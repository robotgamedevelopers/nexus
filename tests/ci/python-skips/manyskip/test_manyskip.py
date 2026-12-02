import unittest


class Mixed(unittest.TestCase):
    def test_a(self):
        pass

    def test_b(self):
        pass

    def test_c(self):
        self.skipTest("planted: a skip dealt to one worker of several fails the run")

    def test_d(self):
        pass
